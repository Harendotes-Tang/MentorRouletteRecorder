using System.Security.Cryptography;
using System.Text.Json;

namespace MentorRecorder.Collector.Replay;

/// <summary>校验离线回放样本的 SHA-256 并读取 JSON；各加载器负责验证具体内容。</summary>
internal static class VerifiedFixtureFile
{
    /// <summary>返回已通过哈希校验的 JSON 文档及小写摘要；校验或反序列化失败时抛出数据异常。</summary>
    /// <param name="path">样本路径；为空时抛出参数异常，文件读取错误直接传给调用者。</param>
    /// <param name="label">加载器原有错误消息前缀，用于区分两种回放格式。</param>
    internal static (T Document, string Sha256) ReadJson<T>(string path, string label) where T : class
    {
        ArgumentException.ThrowIfNullOrEmpty(path);
        var fullPath = Path.GetFullPath(path);
        var bytes = File.ReadAllBytes(fullPath);
        var actualHash = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
        var sidecarPath = fullPath + ".sha256";
        if (!File.Exists(sidecarPath))
        {
            throw new InvalidDataException(label + " SHA-256 sidecar is missing: " + sidecarPath);
        }

        var expectedHash = File.ReadAllText(sidecarPath).Trim().ToLowerInvariant();
        if (expectedHash.Length != 64 || !string.Equals(expectedHash, actualHash, StringComparison.Ordinal))
        {
            throw new InvalidDataException(label + " SHA-256 mismatch");
        }

        try
        {
            var document = JsonSerializer.Deserialize<T>(bytes)
                ?? throw new InvalidDataException(label + " document is empty");
            return (document, actualHash);
        }
        catch (JsonException error)
        {
            throw new InvalidDataException(label + " JSON is invalid", error);
        }
    }
}
