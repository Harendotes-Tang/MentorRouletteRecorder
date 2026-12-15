using System.Text;
using System.Text.Json;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Only version and update policy affect the result. Malformed documents are refused whole,
/// with a reason that never repeats the file's content.
/// </summary>
public sealed class UpdateMetadataTests
{
    private static UpdateMetadataReadResult Read(string text) =>
        UpdateMetadata.Read(Encoding.UTF8.GetBytes(text));

    [Theory]
    [InlineData("1.2.3")]
    [InlineData("999999.000001.012345")]
    public void AVersionOfThreeNumbersIsRead(string version)
    {
        var result = Read($$"""{"version":"{{version}}"}""");

        Assert.True(result.IsReadable);
        Assert.Equal(version, result.Version);
        Assert.Null(result.Policy);
        Assert.Null(result.Refusal);
    }

    [Fact]
    public void EligibleRegionsSelectTheirNewestTargetByNumericVersion()
    {
        var result = Read("""
            {"version":"1.10.4","commit":"ignored","update_policy":{
                "all":"1.9.9","CN":"1.10.4","TC":"1.10.3","GLOBAL":"1.10.1","security":"1.9.8"}}
            """);

        Assert.True(result.IsReadable);
        Assert.Equal("1.10.4", result.Version);
        var policy = Assert.IsType<UpdatePolicy>(result.Policy);
        Assert.Equal("1.9.8", policy.Security);
        Assert.Equal("1.9.9", policy.Select(new HashSet<Region>()));
        Assert.Equal("1.9.9", policy.Select(new HashSet<Region> { Region.Unknown }));
        Assert.Equal("1.10.1", policy.Select(new HashSet<Region> { Region.Global }));
        Assert.Equal("1.10.3", policy.Select(new HashSet<Region> { Region.Global, Region.Tc }));
        Assert.Equal("1.10.4", policy.Select(new HashSet<Region> { Region.Cn, Region.Tc }));
    }

    [Theory]
    [InlineData(null)]
    [InlineData("2.0.0")]
    public void UniversalReleaseRoundTripsWithAllFiveKeys(string? security)
    {
        var policy = new UpdatePolicy("2.0.0", "2.0.0", "2.0.0", "2.0.0", security);
        var json = JsonSerializer.SerializeToElement(policy);
        Assert.Equal(new[] { "CN", "GLOBAL", "TC", "all", "security" },
            json.EnumerateObject().Select(property => property.Name).Order(StringComparer.Ordinal));
        var result = Read(JsonSerializer.Serialize(new { version = "2.0.0", update_policy = policy }));
        Assert.Equal(policy, result.Policy);
    }

    [Theory]
    [InlineData("null")]
    [InlineData("[]")]
    [InlineData("false")]
    [InlineData("{}")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","GLOBAL":"1.0.0"}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","GLOBAL":"1.0.0","security":null,"x":0}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","GLOBAL":"1.0.0","security":null,"security":null}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","global":"1.0.0","security":null}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","GLOBAL":null,"security":null}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":1,"GLOBAL":"1.0.0","security":null}""")]
    [InlineData("""{"all":"1.0.0","CN":"2.0.0","TC":"1.0.0","GLOBAL":"1.0.0","security":false}""")]
    public void ExplicitPolicyRequiresExactlyFiveTypedKeys(string policy)
    {
        var result = Read($$"""{"version":"2.0.0","update_policy":{{policy}}}""");
        Assert.Equal("INVALID:update_policy", result.Refusal);
        Assert.Null(result.Version);
        Assert.Null(result.Policy);
    }

    [Theory]
    [InlineData("1.0.0-beta.1", "2.0.0", "1.0.0", "1.0.0", null)]
    [InlineData("1.0.0", "2.0.0", "1.1.0-beta", "1.0.0", null)]
    [InlineData("1.0.0", "2.0.0", "1.0.0", "1.0.0", "PRIVATE")]
    [InlineData("1.0.0", "2.0.0", "1.0.0", "1.0.0", "1.0.1")]
    [InlineData("1.0.0", "2.0.0", "0.9.9", "1.0.0", null)]
    [InlineData("1.0.0", "2.0.0", "1.0.0", "2.0.1", null)]
    [InlineData("1.0.0", "1.1.0", "1.0.0", "1.0.0", null)]
    public void InvalidVersionOrRangeRejectsTheEntireRelease(string all, string cn, string tc, string global, string? security)
    {
        var policy = new UpdatePolicy(all, cn, tc, global, security);
        var result = Read(JsonSerializer.Serialize(new { version = "2.0.0", update_policy = policy }));
        Assert.Equal("INVALID:update_policy", result.Refusal);
        Assert.Null(result.Version);
        Assert.Null(result.Policy);
    }

    [Fact]
    public void EveryOtherKeyIsIgnored()
    {
        var result = Read(
            "{\"schema_version\": 4, \"version\": \"0.9.2\", \"commit\": \"deadbeef\", " +
            "\"assets\": [{\"name\": \"x\"}], \"notes\": null}");

        Assert.True(result.IsReadable);
        Assert.Equal("0.9.2", result.Version);
    }

    [Fact]
    public void AByteOrderMarkIsTolerated()
    {
        var bytes = new byte[] { 0xEF, 0xBB, 0xBF }
            .Concat(Encoding.UTF8.GetBytes("{\"version\": \"2.0.0\"}"))
            .ToArray();

        var result = UpdateMetadata.Read(bytes);

        Assert.True(result.IsReadable);
        Assert.Equal("2.0.0", result.Version);
    }

    [Theory]
    [InlineData("", "NOT_JSON")]
    [InlineData("   ", "NOT_JSON")]
    [InlineData("{\"version\": \"1.2.3\"", "NOT_JSON")]
    [InlineData("{\"version\": \"1.2.3\",}", "NOT_JSON")]
    [InlineData("// nothing\n{\"version\": \"1.2.3\"}", "NOT_JSON")]
    [InlineData("[{\"version\": \"1.2.3\"}]", "NOT_AN_OBJECT")]
    [InlineData("\"1.2.3\"", "NOT_AN_OBJECT")]
    [InlineData("null", "NOT_AN_OBJECT")]
    [InlineData("{\"version\": \"1.2.3\", \"version\": \"9.9.9\"}", "DUPLICATE_KEY")]
    [InlineData("{}", "MISSING:version")]
    [InlineData("{\"Version\": \"1.2.3\"}", "MISSING:version")]
    [InlineData("{\"version\": null}", "INVALID:version")]
    [InlineData("{\"version\": 123}", "INVALID:version")]
    [InlineData("{\"version\": \"v1.2.3\"}", "INVALID:version")]
    [InlineData("{\"version\": \"1.2\"}", "INVALID:version")]
    [InlineData("{\"version\": \"1.2.3-rc.1\"}", "INVALID:version")]
    [InlineData("{\"version\": \" 1.2.3\"}", "INVALID:version")]
    [InlineData("{\"version\": \"1000000.0.0\"}", "INVALID:version")]
    [InlineData("{\"version\": \"1.0000000.0\"}", "INVALID:version")]
    [InlineData("{\"version\": \"1.0.9999999\"}", "INVALID:version")]
    public void AnythingElseIsRefusedWithAReason(string text, string refusal)
    {
        var result = Read(text);

        Assert.False(result.IsReadable);
        Assert.Equal(refusal, result.Refusal);
        Assert.Null(result.Version);
    }

    [Fact]
    public void BytesThatAreNotUtf8AreRefused()
    {
        var result = UpdateMetadata.Read(new byte[] { 0x7B, 0xFF, 0xFE, 0x7D });

        Assert.False(result.IsReadable);
        Assert.Equal("NOT_JSON", result.Refusal);
    }

    [Fact]
    public void ADeeplyNestedDocumentIsRefusedRatherThanWalked()
    {
        var nested = string.Concat(Enumerable.Repeat("{\"a\":", 64)) + "1" +
            string.Concat(Enumerable.Repeat("}", 64));

        Assert.Equal("NOT_JSON", Read(nested).Refusal);
    }

    [Fact]
    public void ARefusalNeverRepeatsTheDocument()
    {
        var result = Read("{\"version\": \"PRIVATE-MARKER\"}");

        Assert.Equal("INVALID:version", result.Refusal);
        Assert.DoesNotContain("PRIVATE-MARKER", result.Refusal, StringComparison.Ordinal);
    }
}
