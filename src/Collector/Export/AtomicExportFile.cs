using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Export;

/// <summary>
/// 在目标目录暂存完整文件，再以同卷重命名提交。写入、校验或提交失败时只清理本次
/// 临时文件，既有目标保留；禁止覆盖的约束由提交原语执行，不能仅依赖预检查。
/// 每一步文件操作都经 <see cref="DataRootFile"/>：以管理员身份运行时，数据目录中的链接一律拒绝，
/// 不经它写入、改名或删除（docs/privacy-boundary.md §4.4）。
/// </summary>
internal sealed class AtomicExportFile : IDisposable
{
    /// <summary>暂存文件名前缀；进程被强杀后由 <see cref="BackupService"/> 在托管目录内清理。</summary>
    internal const string TemporaryPrefix = ".mentor-export-";

    private readonly string _targetPath;
    private readonly bool _overwrite;
    private bool _committed;

    /// <summary>预检查目标并独占创建空临时文件；调用者负责关闭写入句柄后再提交。</summary>
    internal AtomicExportFile(string targetPath, bool overwrite)
    {
        _targetPath = targetPath;
        _overwrite = overwrite;
        ExportPaths.PrepareDestination(targetPath, overwrite);
        TemporaryPath = Path.Combine(Path.GetDirectoryName(targetPath)!,
            TemporaryPrefix + Guid.NewGuid().ToString("N") + ".tmp");
        using var reservation = DataRootFile.Open(
            TemporaryPath, FileMode.CreateNew, FileAccess.Write, FileShare.None);
    }

    /// <summary>本次操作拥有的空文件路径；也可交给要求空目标的 VACUUM INTO。</summary>
    internal string TemporaryPath { get; }

    /// <summary>
    /// 以管理员身份运行、暂存文件位于数据目录中时，经核对后占住它（允许读写、不允许删除），直到返回值释放：
    /// 交给按路径打开它的 SQLite（VACUUM INTO）写入期间，普通程序无法把它换成链接。其余情况返回 null，与此前相同。
    /// 提交与清理之前须先释放。
    /// </summary>
    internal IDisposable? HoldForPathWriter() =>
        DataRootFile.IsGuarded(TemporaryPath)
            ? DataRootFile.Open(TemporaryPath, FileMode.Open, FileAccess.Write, FileShare.ReadWrite)
            : null;

    /// <summary>
    /// 刷新暂存内容，按需校验，再发布到目标。校验器返回 false 时不触碰目标。
    /// 不允许覆盖时，并发创建的目标同样使提交失败；允许覆盖时也不先截断旧文件。
    /// </summary>
    internal void Commit(Func<string, bool>? verify = null, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        using (var file = DataRootFile.Open(
                   TemporaryPath, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            file.Flush(flushToDisk: true);
        }

        if (verify is not null && !verify(TemporaryPath))
        {
            throw new CollectorException(ErrorCodes.ExportFailed,
                CollectorTexts.ExportIntegrityFailed(),
                new Dictionary<string, object?> { ["target_path"] = _targetPath });
        }

        // 刷盘或校验期间也可能取消；提交前最后检查，发布后不再把成功改报为取消。
        cancellationToken.ThrowIfCancellationRequested();
        // TemporaryPath 与目标位于同一目录；系统重命名一次性完成替换或拒绝覆盖。
        DataRootFile.Move(TemporaryPath, _targetPath, _overwrite);
        _committed = true;
    }

    /// <summary>同步写入并提交；writer 抛出的异常会清理临时文件，目标保持原状。</summary>
    internal static void Write(string targetPath, bool overwrite, Action<Stream> writer,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(writer);
        cancellationToken.ThrowIfCancellationRequested();
        using var pending = new AtomicExportFile(targetPath, overwrite);
        using (var file = DataRootFile.Open(
                   pending.TemporaryPath, FileMode.Open, FileAccess.Write, FileShare.None))
        {
            writer(file);
        }
        pending.Commit(cancellationToken: cancellationToken);
    }

    /// <summary>未提交时尽力删除自身暂存文件，不删除目标，也不覆盖原始失败。</summary>
    public void Dispose()
    {
        if (_committed) return;
        try { DataRootFile.Delete(TemporaryPath); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
    }
}
