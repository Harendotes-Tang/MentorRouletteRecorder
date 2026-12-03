using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Which cards an automatic capture reads as the host network changes: the plan follows the usable cards and the
/// card selected for the game, an explicit choice never grows, and discovery that cannot answer invents nothing.
/// </summary>
public sealed class NetworkRecoveryCardTests : NetworkRecoveryTestBase
{
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void RemovingAnInterfaceOrChangingItsAddressesRebuildsTheEffectivePlan(bool remove)
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("virtual", "10.24.0.2", "10.24.0.3");
        fixture.Start();
        if (remove) fixture.Adapters.Remove("virtual");
        else fixture.Adapters.Replace("virtual", "10.24.0.4");

        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        Assert.Equal(2, fixture.Sources.Count);
        if (remove) Assert.DoesNotContain(fixture.Plan.Bindings, binding => binding.AdapterId == "virtual");
        else Assert.Equal(new[] { "10.24.0.4" }, Assert.Single(fixture.Plan.Bindings,
            binding => binding.AdapterId == "virtual").LocalAddresses.Select(address => address.ToString()));
    }

    [Fact]
    public void RemovingTheOldSelectionAutomaticallyFollowsTheNewUsableInterface()
    {
        using var fixture = new Fixture();
        fixture.Start();
        fixture.Adapters.Remove("wifi");
        fixture.Adapters.Add("virtual", "10.24.0.2");
        fixture.Tcp.With(Fixture.FirstPid, "10.24.0.2");
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        Assert.Equal(2, fixture.Sources.Count);
        Assert.Equal("virtual", fixture.Source.Inner.LastOptions!.AdapterId);
        Assert.Equal("virtual", Assert.Single(fixture.Plan.Bindings).AdapterId);
    }

    [Fact]
    public void AnExplicitSelectionNeverExpandsOrStartsAutomaticRecovery()
    {
        using var fixture = new Fixture();
        fixture.Start("wifi");
        fixture.Adapters.Add("virtual", "10.24.0.2");
        fixture.Tcp.With(Fixture.FirstPid, "10.24.0.2");
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(61_000);
        fixture.Tick(200_000);

        Assert.Single(fixture.Sources);
        Assert.Equal("wifi", Assert.Single(fixture.Plan.Bindings).AdapterId);
        Assert.False(fixture.Plan.Automatic);
        Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
        Assert.NotNull(fixture.Status.Hint);
    }

    /// <summary>
    /// Audit 2026-12-02, A1-1. At the title screen the 加速器 card that has just come up is the
    /// routed one, and Npcap does not list it yet. With the production multi-card reader the start
    /// is refused rather than run on the Wi-Fi card, so the follow poll opens the 加速器 card on the
    /// next tick, before the game connects over it.
    /// </summary>
    [Fact]
    public void ASelectedCardNpcapDoesNotYetListIsOpenedOnTheNextTickInsteadOfAnotherCard()
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("accel", "10.24.0.2");
        fixture.Adapters.Route("accel");
        fixture.Tcp.With(Fixture.FirstPid);
        var listed = false;
        var opened = new List<string>();
        fixture.NativeReaders = binding => new ScriptedNativeReader(() =>
        {
            if (binding.AdapterId == "accel" && !listed) throw NpcapPacketReader.AdapterListChanged("accel");
            opened.Add(binding.AdapterId);
        });

        fixture.Tick(1_000);

        Assert.Equal(CaptureControllerState.Idle, fixture.Controller.State);
        Assert.Empty(opened);
        Assert.Equal(CollectorTexts.CaptureStartAdapterListChanged().Key, fixture.Status.LastErrorText?.Key);

        listed = true;
        fixture.Tick(2_000);

        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.Equal("accel", fixture.Status.AdapterId);
        Assert.Equal(new[] { "accel", "wifi" }, opened);
        Assert.Equal(2, fixture.Sources.Count);
    }

    /// <summary>
    /// Audit 2026-12-02, A1-1. The routed 加速器 card is listed but cannot be opened, so the session
    /// runs on the Wi-Fi card. It is left alone at the title screen, and replaced on the first tick
    /// after the game connects over the card it does not read, not at the next fifteen-second
    /// inspection.
    /// </summary>
    [Fact]
    public void ASessionRunningWithoutItsSelectedCardIsReplacedOnTheTickTheGameConnectsOverIt()
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("accel", "10.24.0.2");
        fixture.Adapters.Route("accel");
        fixture.Tcp.With(Fixture.FirstPid);
        fixture.NativeReaders = binding => new ScriptedNativeReader(() =>
        {
            if (binding.AdapterId == "accel") throw new IOException("synthetic card that cannot be opened");
        });

        fixture.Tick(1_000);
        var original = fixture.Source;
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.Equal("wifi", fixture.Status.AdapterId);
        Assert.Equal(1, fixture.Status.NetworkPath.CaptureOpenFailures);

        fixture.Tick(2_000);
        fixture.Tick(3_000);
        Assert.Single(fixture.Sources);

        // The player logs in: the lobby connection runs over the card that is not read.
        fixture.Tcp.With(Fixture.FirstPid, "10.24.0.2");
        fixture.Tick(4_000);
        fixture.Tick(4_000);

        Assert.Equal(2, fixture.Sources.Count);
        Assert.Equal(1, original.Inner.StopCount);
        Assert.Equal(PathRecoveryState.Recovering, fixture.Status.PathRecovery.State);
        Assert.Equal(1, fixture.Status.PathRecovery.Attempts);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void UnknownAdapterOrTcpQueriesDoNotInventAnEmptyTopology(bool failTcp)
    {
        using var fixture = new Fixture();
        fixture.Start();
        fixture.Source.Inner.PushOpcode(0x142);
        if (failTcp) fixture.Tcp.Failure = new InvalidOperationException("synthetic unavailable TCP table");
        else fixture.Adapters.Failure = true;
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(15_000);
        fixture.Tick(30_000);
        fixture.Tick(61_000);
        fixture.Tick(200_000);

        Assert.Single(fixture.Sources);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.Equal(0, fixture.Source.Inner.StopCount);
        Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
    }

    [Fact]
    public void SubscriptionFailureLeavesPeriodicDiscoveryAvailable()
    {
        using var fixture = new Fixture(subscriptionFails: true);
        fixture.Start();
        fixture.Adapters.Add("virtual", "10.24.0.2");
        fixture.Tick(15_000);
        fixture.Tick(15_000);

        Assert.Equal(1, fixture.SubscriptionCount);
        Assert.Equal(2, fixture.Sources.Count);
        Assert.Contains(fixture.Plan.Bindings, binding => binding.AdapterId == "virtual");
    }
}
