using System.Security.Cryptography;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// What a Collector running with an elevated token lets Machina map into itself
/// (docs/privacy-boundary.md section 4.3; review 2026-12-14, item 2).
///
/// The game is chosen by process name, and both Oodle modes map a file into this process: the
/// game executable (<see cref="OodleMode.FfxivTcp"/> - Machina's built-in table, a donor's
/// patterns and a set found on this machine alike) or the library a setting in the user's own
/// data directory names (<see cref="OodleMode.LibraryTcp"/>). Elevated, that would let any
/// program of the same user run its code at high integrity just by taking the game's name, the
/// very step the pipe's integrity label is there to deny (G-1). So, elevated:
///
/// <list type="number">
/// <item><description>The executable is accepted only when its SHA-256 and size are those a signature profile shipped
/// in the installation folder records, CANDIDATE or VERIFIED alike: the question here is whether this is the game's own
/// file, which either answers, not whether the profile's signatures were checked against real traffic - that risk stays
/// with the signature runtime's exact RVAs and its crash marker (review 2026-12-16, H2). It is hashed afresh through a
/// handle that refuses writers and deletion, not through <see cref="GameExecutableHash"/>, whose cache trusts a write
/// time and a length.</description></item>
/// <item><description>The bytes read through that same handle are copied into <see cref="ElevatedOodleArea"/>, a folder
/// only administrators may write, hashed again there, and that copy - pinned the same way - is what Machina is given:
/// replacing the game's own file, or a link on the way to it, changes nothing that is loaded.</description></item>
/// <item><description>While Machina initializes, this process's temp folder points into that area too
/// (<see cref="RedirectTemp"/>): Machina copies the file it is given into <c>%TEMP%\Machina.FFXIV</c> and loads that
/// copy (OodleNative_Ffxiv.Initialize, Path.GetTempPath), and in the user's own temp folder another program could
/// overwrite it between the copy and the load.</description></item>
/// <item><description>The user-supplied library is not loaded at all.</description></item>
/// </list>
///
/// Not elevated, nothing is read, copied or redirected. Elevated means the elevated half of a split token
/// (<see cref="WindowsNpcapEnvironment.SplitTokenElevated"/>): with UAC off, or for the built-in Administrator, every
/// program of the user runs with the same token and there is no ordinary program to keep out (review 2026-12-16, M24).
/// A development build runs from a folder its user can write; see <see cref="ElevatedOodleArea"/> for what that leaves.
/// </summary>
internal sealed class ElevatedOodleGate : IDisposable
{
    /// <summary>Detail token of a refused executable, in the error and the local log.</summary>
    internal const string UnrecognisedExecutable = "ELEVATED_EXECUTABLE_UNRECOGNISED";

    /// <summary>
    /// Detail token of a game executable, or its protected copy, that cannot be read just now: another program holds
    /// it open for writing (a patcher), or another elevated start is using the same copy. Not an unknown file and not
    /// an untrusted folder; a later start may well go through (review 2026-12-16, gate refusal reasons).
    /// </summary>
    internal const string UnreadableExecutable = "ELEVATED_EXECUTABLE_UNREADABLE";

    /// <summary>Detail token of a refused user-supplied Oodle library.</summary>
    internal const string LibraryRefused = "ELEVATED_OODLE_LIBRARY_REFUSED";

    /// <summary>Detail token of a protected folder that cannot be trusted, or a copy that did not come out whole.</summary>
    internal const string FolderUnsafe = "ELEVATED_PROTECTED_FOLDER_UNSAFE";

    /// <summary>Key of the detail that carries one of the tokens above.</summary>
    internal const string DetailKey = "oodle";

    // One redirection of the process's temp folder at a time.
    private static readonly object TempGate = new();

    private readonly FileStream? _sourcePin;
    private readonly FileStream? _copyPin;
    private readonly string? _copyPath;
    private readonly ElevatedOodleArea? _area;

    private ElevatedOodleGate(FileStream? sourcePin = null, FileStream? copyPin = null, string? copyPath = null,
        ElevatedOodleArea? area = null)
    {
        _sourcePin = sourcePin;
        _copyPin = copyPin;
        _copyPath = copyPath;
        _area = area;
    }

    /// <summary>The temp folder Machina is pointed at while it initializes; null when nothing is redirected.</summary>
    internal string? TempRoot => _area?.TempPath;

    /// <summary>
    /// The start to carry on with: elevated, the same start with the verified copy as its game executable; otherwise
    /// <paramref name="options"/> itself.
    /// </summary>
    /// <param name="options">The start being gated.</param>
    internal CaptureStartOptions Effective(CaptureStartOptions options) =>
        _copyPath is null ? options : options with { GameExecutablePath = _copyPath };

    /// <summary>
    /// Lets the start go on: a gate that holds nothing when this process is not elevated, or one that holds the
    /// verified copy in the protected folder. Throws the refusal otherwise, having changed nothing.
    /// </summary>
    /// <param name="options">The start being gated.</param>
    /// <param name="elevated">Whether this process holds the elevated half of a split token.</param>
    /// <param name="profileRoot">Shipped profile root; <see cref="ProfileCatalog.FindDefaultRoot()"/> when null.</param>
    /// <param name="logger">Local diagnostics.</param>
    /// <param name="area">The protected folder's place and owners; the installation folder's when null.</param>
    internal static ElevatedOodleGate Enter(
        CaptureStartOptions options, bool elevated, string? profileRoot, RotatingFileLogger logger,
        ElevatedOodleArea.Policy? area = null)
    {
        ArgumentNullException.ThrowIfNull(options);
        ArgumentNullException.ThrowIfNull(logger);
        if (!elevated)
        {
            return new ElevatedOodleGate();
        }

        if (options.Oodle == OodleMode.LibraryTcp)
        {
            throw Refuse(logger, LibraryRefused, "library", null, 0);
        }

        if (string.IsNullOrWhiteSpace(options.GameExecutablePath))
        {
            // Nothing to map: Machina reports the missing file itself.
            return new ElevatedOodleGate();
        }

        FileStream pin;
        try
        {
            pin = new FileStream(options.GameExecutablePath, FileMode.Open, FileAccess.Read, FileShare.Read,
                bufferSize: 1 << 20, FileOptions.SequentialScan);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // Held open for writing by another program (a patcher), or gone for the moment: not an unknown file, so the
            // player is not told to update (review 2026-12-16, gate refusal reasons).
            throw Refuse(logger, UnreadableExecutable, "unreadable:" + ex.GetType().Name, null, 0);
        }
        catch (Exception ex) when (ex is ArgumentException or NotSupportedException)
        {
            // A path no file can have.
            throw Refuse(logger, UnrecognisedExecutable, "unreadable:" + ex.GetType().Name, null, 0);
        }

        ElevatedOodleArea? opened = null;
        FileStream? copyPin = null;
        string? copyPath = null;
        try
        {
            var size = pin.Length;
            var hash = Hash(pin);
            var directory = OodleSignatureProfile.DirectoryUnder(profileRoot ?? ProfileCatalog.FindDefaultRoot());
            if (OodleSignatureProfile.FindRecordedExecutable(directory, hash, size) is not { } profile)
            {
                throw Refuse(logger, UnrecognisedExecutable, "no_shipped_profile", hash, size);
            }

            opened = ElevatedOodleArea.TryOpen(area ?? ElevatedOodleArea.Policy.Installed, out var problem)
                ?? throw Refuse(logger, FolderUnsafe, problem, hash, size);
            copyPath = Path.Combine(opened.RootPath, hash + ".exe");
            copyPin = CopyVerified(pin, copyPath, hash, size)
                ?? throw Refuse(logger, FolderUnsafe, "copy_mismatch", hash, size);

            logger.Write(LogLevel.Info, "capture", "oodle_elevated_executable_accepted", new Dictionary<string, object?>
            {
                ["profile_id"] = profile.Id,
                ["exe_hash_prefix"] = GameExecutableHash.Prefix(hash),
            });
            var gate = new ElevatedOodleGate(pin, copyPin, copyPath, opened);
            opened = null;
            copyPin = null;
            return gate;
        }
        catch (IOException ex) when (copyPath is not null && InUseOrGone(ex))
        {
            // Another elevated start holds the same copy, or removed it as a leftover between its writing and its
            // pinning: two starts at once, not a folder an ordinary program has changed (review 2026-12-16).
            throw Refuse(logger, UnreadableExecutable, "copy_busy:" + ex.GetType().Name, null, 0);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            throw Refuse(logger, FolderUnsafe, "copy_failed:" + ex.GetType().Name, null, 0);
        }
        finally
        {
            if (copyPin is not null || opened is not null)
            {
                copyPin?.Dispose();
                DeleteQuietly(copyPath);
                opened?.Dispose();
                pin.Dispose();
            }
            else if (copyPath is null)
            {
                pin.Dispose();
            }
        }
    }

    /// <summary>
    /// Points this process's temp folder into the protected folder until the result is disposed, so the copy Machina
    /// makes and loads lands where no ordinary program can write. Nothing when no folder is held. Throws, having
    /// changed nothing, when the temp folder does not follow.
    /// </summary>
    internal IDisposable RedirectTemp()
    {
        if (_area is null)
        {
            return NoRedirect.Instance;
        }

        Monitor.Enter(TempGate);
        var tmp = Environment.GetEnvironmentVariable("TMP");
        var temp = Environment.GetEnvironmentVariable("TEMP");
        var redirect = new TempRedirect(tmp, temp);
        try
        {
            Environment.SetEnvironmentVariable("TMP", _area.TempPath);
            Environment.SetEnvironmentVariable("TEMP", _area.TempPath);
            var now = Path.TrimEndingDirectorySeparator(Path.GetFullPath(Path.GetTempPath()));
            if (!string.Equals(now, Path.TrimEndingDirectorySeparator(_area.TempPath), StringComparison.OrdinalIgnoreCase))
            {
                throw new CollectorException(ErrorCodes.Internal, CollectorTexts.CaptureOodleElevatedFolderUnsafe(),
                    new Dictionary<string, object?> { [DetailKey] = FolderUnsafe });
            }

            return redirect;
        }
        catch
        {
            redirect.Dispose();
            throw;
        }
    }

    /// <summary>True when <paramref name="error"/> is this gate's refusal of an unknown executable.</summary>
    /// <param name="error">Error a capture start failed with.</param>
    internal static bool RefusedExecutable(Exception error) => Token(error) is UnrecognisedExecutable;

    /// <summary>True when <paramref name="error"/> is this gate's refusal of an executable it could not read just now.</summary>
    /// <param name="error">Error a capture start failed with.</param>
    internal static bool CouldNotReadExecutable(Exception error) => Token(error) is UnreadableExecutable;

    /// <summary>True when <paramref name="error"/> is this gate's refusal of the protected folder or the copy in it.</summary>
    /// <param name="error">Error a capture start failed with.</param>
    internal static bool RefusedFolder(Exception error) => Token(error) is FolderUnsafe;

    /// <summary>Releases both files and the folder, and deletes the verified copy: Machina has made its own by now.</summary>
    public void Dispose()
    {
        _copyPin?.Dispose();
        _sourcePin?.Dispose();
        DeleteQuietly(_copyPath);
        _area?.Dispose();
    }

    private static string? Token(Exception error) =>
        error is CollectorException { Details: { } details } && details.TryGetValue(DetailKey, out var token)
            ? token as string
            : null;

    private static string Hash(Stream stream) => Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();

    /// <summary>
    /// The copy is open in another start (a sharing or lock violation), or that start removed it as a leftover before
    /// this one pinned it.
    /// </summary>
    private static bool InUseOrGone(IOException error)
    {
        const int sharingViolation = 32;
        const int lockViolation = 33;
        return error is FileNotFoundException || (error.HResult & 0xFFFF) is sharingViolation or lockViolation;
    }

    /// <summary>
    /// Writes what <paramref name="source"/> holds to <paramref name="path"/>, reopens it refusing writers and deletion,
    /// and hashes it again; the pinned copy, or null when it is not the verified file.
    /// </summary>
    private static FileStream? CopyVerified(FileStream source, string path, string hash, long size)
    {
        source.Position = 0;
        using (var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            source.CopyTo(output);
        }

        var copy = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, bufferSize: 1 << 20,
            FileOptions.SequentialScan);
        if (copy.Length == size && string.Equals(Hash(copy), hash, StringComparison.Ordinal))
        {
            return copy;
        }

        copy.Dispose();
        return null;
    }

    private static void DeleteQuietly(string? path)
    {
        if (path is null)
        {
            return;
        }

        try
        {
            File.Delete(path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // Removed with the other leftovers when the folder is next opened.
        }
    }

    private static CollectorException Refuse(
        RotatingFileLogger logger, string token, string reason, string? hash, long size)
    {
        logger.Write(LogLevel.Warn, "capture", "oodle_elevated_refused", new Dictionary<string, object?>
        {
            ["refusal"] = token,
            ["reason"] = reason,
            ["exe_hash_prefix"] = hash is null ? null : GameExecutableHash.Prefix(hash),
            ["exe_size"] = hash is null ? null : size,
        });
        return new CollectorException(
            ErrorCodes.Internal,
            token switch
            {
                LibraryRefused => CollectorTexts.CaptureOodleElevatedLibraryRefused(),
                FolderUnsafe => CollectorTexts.CaptureOodleElevatedFolderUnsafe(),
                UnreadableExecutable => CollectorTexts.CaptureOodleElevatedExecutableUnreadable(),
                _ => CollectorTexts.CaptureOodleElevatedExecutableUnrecognised(),
            },
            new Dictionary<string, object?> { [DetailKey] = token });
    }

    private sealed class NoRedirect : IDisposable
    {
        internal static NoRedirect Instance { get; } = new();

        public void Dispose()
        {
        }
    }

    /// <summary>Puts the temp folder back and lets the next redirection in.</summary>
    private sealed class TempRedirect(string? tmp, string? temp) : IDisposable
    {
        private bool _done;

        public void Dispose()
        {
            if (_done)
            {
                return;
            }

            _done = true;
            try
            {
                Environment.SetEnvironmentVariable("TMP", tmp);
                Environment.SetEnvironmentVariable("TEMP", temp);
            }
            finally
            {
                Monitor.Exit(TempGate);
            }
        }
    }
}
