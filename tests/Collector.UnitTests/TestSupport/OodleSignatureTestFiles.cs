using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Machina.FFXIV.Memory;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>构造测试用 Oodle 签名档案；每次写入独立字典，不共享可变测试状态。</summary>
internal static class OodleSignatureTestFiles
{
    /// <summary>
    /// 将合成签名写入指定目录和文件名；保留调用方提供的构建号、可执行文件身份及 RVA。
    /// stamp 为 false 时保留全零哈希，以便测试加载器拒绝未正确签名的档案。
    /// </summary>
    public static string Write(
        string directory,
        string id,
        string gameBuild,
        string exeSha256,
        long exeSize,
        int resolvedRva = 0x10,
        bool stamp = true,
        string status = OodleSignatureProfile.CandidateStatus)
    {
        Directory.CreateDirectory(directory);
        var document = new Dictionary<string, object>
        {
            ["schema_version"] = OodleSignatureProfile.SupportedSchemaVersion,
            ["region"] = "CN",
            ["game_build"] = gameBuild,
            ["exe_sha256"] = exeSha256,
            ["exe_size"] = exeSize,
            ["generated_at_utc"] = "2026-09-05T00:00:00Z",
            ["source"] = OodleSignatureProfile.FinderSource,
            ["status"] = status,
            ["signatures"] = Enum.GetValues<SignatureType>().ToDictionary(
                type => type.ToString(),
                type => (object)(type is SignatureType.OodleMalloc or SignatureType.OodleFree
                    ? "48 8b ff 15"
                    : "48 8b 00 e8")),
            ["resolved_rvas"] = Enum.GetValues<SignatureType>().ToDictionary(
                type => type.ToString(),
                _ => (object)resolvedRva.ToString("X8", CultureInfo.InvariantCulture)),
            ["profile_sha256"] = new string('0', 64),
        };

        // 仅复用规范化哈希与 UTF-8 写盘；Oodle schema 不包含协议档案的 profile_id。
        return ProfileTestFiles.Write(directory, id, document, stamp, rewriteId: false);
    }

    /// <summary>写入已签名的合成签名档案，绑定到 <paramref name="executable"/> 当前内容的 SHA-256 与大小。</summary>
    public static string WriteFor(string directory, string id, string gameBuild, string executable, int resolvedRva = 0x10,
        string status = OodleSignatureProfile.CandidateStatus)
    {
        var bytes = File.ReadAllBytes(executable);
        var hash = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
        return Write(directory, id, gameBuild, hash, bytes.LongLength, resolvedRva, status: status);
    }

    /// <summary>The test output's e_sqlite3.dll, a real x64 PE image, copied in as the client executable.</summary>
    public static (byte[] Image, string Executable) NativeFixtureAsExecutable(string root)
    {
        var nativeFixture = Path.Combine(AppContext.BaseDirectory, "e_sqlite3.dll");
        Assert.True(File.Exists(nativeFixture), "The x64 test output must contain e_sqlite3.dll.");
        var image = File.ReadAllBytes(nativeFixture);
        var executable = Path.Combine(root, "ffxiv_dx11.exe");
        File.WriteAllBytes(executable, image);
        return (image, executable);
    }

    /// <summary>
    /// Writes a VERIFIED/CANDIDATE profile bound to *another* executable whose patterns are
    /// unique byte runs taken from <paramref name="image"/> (or runs that do not occur in it).
    /// </summary>
    public static void WriteDonor(
        string root, byte[] image, string build, string status, bool fit = true,
        IReadOnlyList<(SignatureType Type, string Pattern)>? replace = null)
    {
        var directory = Path.Combine(root, OodleSignatureProfile.DirectoryName);
        Directory.CreateDirectory(directory);
        var patterns = new Dictionary<string, object>();
        var sections = OodleSignatureRuntime.PeSections(image);
        var offset = 0x1000;
        foreach (var type in Enum.GetValues<SignatureType>())
        {
            // A pattern must end at a resolvable call operand: `ff 15` for the allocator
            // pair, `e8` for everything else.
            var indirect = type is SignatureType.OodleMalloc or SignatureType.OodleFree;
            string text;
            var replaced = replace?.Where(given => given.Type == type).Select(given => given.Pattern).FirstOrDefault();
            if (replaced is not null)
            {
                text = replaced;
            }
            else if (fit)
            {
                while (true)
                {
                    var ends = indirect
                        ? image[offset + 8] == 0xff && image[offset + 9] == 0x15
                        : image[offset + 8] == 0xe8;
                    if (ends)
                    {
                        var run = image.AsSpan(offset, indirect ? 10 : 9).ToArray();
                        text = string.Join(' ', run.Select(b => b.ToString("x2")));
                        OodleSignaturePattern.TryParse(text, out var pattern, out _);
                        // A call site both the donor check and the search accept (audit
                        // 2026-11-20, A2-1: the search takes only calls inside code).
                        var hits = OodleSignaturePattern.FindAll(pattern, image, limit: 2);
                        var target = hits.Count == 1
                            ? OodleSignaturePattern.ResolveRelativeTarget(image, hits[0], pattern.Length)
                            : null;
                        if (hits.Count == 1 && target is > 0 && target < image.Length &&
                            OodleSignatureDiscovery.IsCallSite(image, sections, hits[0], pattern))
                        {
                            offset += 64;
                            break;
                        }
                    }

                    offset += 1;
                }
            }
            else
            {
                text = indirect ? "de ad be ef de ad be ef ff 15" : "de ad be ef de ad be ef e8";
            }

            patterns[type.ToString()] = text;
        }

        var otherHash = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes("other executable " + build)))
            .ToLowerInvariant();
        var document = new Dictionary<string, object?>
        {
            ["schema_version"] = OodleSignatureProfile.SupportedSchemaVersion,
            ["region"] = "CN",
            ["game_build"] = build,
            ["exe_sha256"] = otherHash,
            ["exe_size"] = image.LongLength + 1,
            ["generated_at_utc"] = "2026-09-05T00:00:00Z",
            ["source"] = OodleSignatureProfile.FinderSource,
            ["status"] = status,
            ["signatures"] = patterns,
            ["resolved_rvas"] = Enum.GetValues<SignatureType>().ToDictionary(
                type => type.ToString(), _ => (object)"00000010"),
            ["profile_sha256"] = new string('0', 64),
        };
        var json = JsonSerializer.Serialize(document, new JsonSerializerOptions { WriteIndented = true });
        document["profile_sha256"] = ProfileLoader.ComputeProfileHash(json);
        json = JsonSerializer.Serialize(document, new JsonSerializerOptions { WriteIndented = true });
        File.WriteAllText(Path.Combine(directory, "cn." + build + ".json"), json, new UTF8Encoding(false));
    }
}
