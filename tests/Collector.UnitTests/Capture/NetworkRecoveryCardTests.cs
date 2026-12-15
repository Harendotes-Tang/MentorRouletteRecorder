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
    public async Task ValidationDuringReplacementPreflightDoesNotSpendTheNextStart(bool retryFactory)
    {
        using var fixture = new Fixture();
        fixture.Start();
        fixture.Adapters.Add("virtual", "10.24.0.2");
        fixture.Notify(100);
        fixture.Tick(2_100);
        Assert.Equal(CaptureControllerState.Idle, fixture.Controller.State);
        AssertRecovering(fixture.Status, 1);
        if (retryFactory)
        {
            fixture.FactoryFails = true;
            fixture.Tick(2_100);
            fixture.FactoryFails = false;
        }

        var now = retryFactory ? 32_100 : 2_100;
        fixture.Adapters.PauseNextRead();
        var poll = Task.Run(() => fixture.Tick(now));
        Assert.True(fixture.Adapters.Entered.Wait(TimeSpan.FromSeconds(5)));
        using (fixture.Ownership.Acquire())
        {
            fixture.Adapters.Release();
            await poll.WaitAsync(TimeSpan.FromSeconds(5));
            Assert.Equal(CaptureControllerState.Idle, fixture.Controller.State);
            Assert.Equal(1, fixture.Status.PathRecovery.Attempts);
        }

        fixture.Tick(now + 1_000);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.Equal(retryFactory ? 2 : 1, fixture.Status.PathRecovery.Attempts);
        Assert.Equal(2, fixture.Sources.Count);
    }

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
    /// inspection. Audit 2026-12-06, A1-1: the title screen as it is, with the client's web
    /// connections running over the routed card; they are not the game connecting over it.
    /// </summary>
    [Fact]
    public void ASessionRunningWithoutItsSelectedCardIsReplacedOnTheTickTheGameConnectsOverIt()
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("accel", "10.24.0.2");
        fixture.Adapters.Route("accel");
        fixture.Tcp.With(Fixture.FirstPid);
        fixture.Web.With(Fixture.FirstPid, "10.24.0.2");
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
        Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);

        // The player logs in: the lobby connection runs over the card that is not read.
        fixture.Tcp.With(Fixture.FirstPid, "10.24.0.2");
        fixture.Tick(4_000);
        fixture.Tick(4_000);

        Assert.Equal(2, fixture.Sources.Count);
        Assert.Equal(1, original.Inner.StopCount);
        Assert.Equal(PathRecoveryState.Recovering, fixture.Status.PathRecovery.State);
        Assert.Equal(1, fixture.Status.PathRecovery.Attempts);
    }

    /// <summary>
    /// Audit 2026-12-06, A1-1. The player turns on an accelerator, VPN or 梯子 before logging in, or a
    /// vEthernet card comes up. At the title screen nothing can be decoded, so a recovery opened then
    /// could end only at login, after 「自动记录暂不可用」 and then 「未能恢复」. The new card joins the
    /// running session instead, and no recovery starts however long the player stays there.
    /// </summary>
    [Fact]
    public void ACardThatComesUpAtTheTitleScreenJoinsTheSessionWithoutARecovery()
    {
        using var fixture = new Fixture();
        var opened = new List<string>();
        fixture.NativeReaders = binding => new ScriptedNativeReader(() => opened.Add(binding.AdapterId));
        fixture.Tcp.With(Fixture.FirstPid);
        fixture.Web.With(Fixture.FirstPid, "192.0.2.10");
        fixture.Start();
        var original = fixture.Source;

        fixture.Adapters.Add("accel", "198.18.0.1");
        fixture.Notify(100);
        foreach (var now in new long[] { 2_100, 17_100, 40_000, 61_000, 120_000, 200_000 })
        {
            fixture.Tick(now);
            Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
        }

        Assert.Single(fixture.Sources);
        Assert.Equal(0, original.Inner.StopCount);
        Assert.Equal(new[] { "wifi", "accel" }, opened);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
    }

    /// <summary>
    /// Audit 2026-12-06, A1-1. A change at the title screen that is not a card added -- a card's address
    /// changes as Wi-Fi reconnects -- still rebuilds the session on the new plan, under the replacement
    /// throttle, but without a recovery episode the player would see.
    /// </summary>
    [Fact]
    public void APlanThatChangesAtTheTitleScreenIsRebuiltWithoutARecovery()
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("virtual", "10.24.0.2", "10.24.0.3");
        fixture.Tcp.With(Fixture.FirstPid);
        fixture.Web.With(Fixture.FirstPid, "192.0.2.10");
        fixture.Start();
        fixture.Adapters.Replace("virtual", "10.24.0.4");

        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        Assert.Equal(2, fixture.Sources.Count);
        Assert.Equal(new[] { "10.24.0.4" }, Assert.Single(fixture.Plan.Bindings,
            binding => binding.AdapterId == "virtual").LocalAddresses.Select(address => address.ToString()));
        foreach (var now in new long[] { 2_100, 17_100, 61_000, 200_000 })
        {
            fixture.Tick(now);
            Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
        }

        Assert.Equal(2, fixture.Sources.Count);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
    }

    /// <summary>
    /// Re-review 2026-12-06, RV-COL-1. The player has played and gone back to the title screen to switch
    /// characters: the session decoded the game earlier, and the client now holds only its web
    /// connections. A card that comes up there joins the session in place; a plan that changes there is
    /// rebuilt under the throttle. Neither opens a recovery that could end only at the next login.
    /// </summary>
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void ASessionBackAtTheTitleScreenAfterPlayingTakesANetworkChangeWithoutARecovery(bool cardAdded)
    {
        using var fixture = new Fixture();
        var opened = new List<string>();
        fixture.NativeReaders = binding => new ScriptedNativeReader(() => opened.Add(binding.AdapterId));
        if (!cardAdded) fixture.Adapters.Add("virtual", "10.24.0.2", "10.24.0.3");
        fixture.Start();
        var original = fixture.Source;
        original.Inner.PushOpcode(0x142);

        // Back at the title screen: the game's own connections are closed, its web connections stay.
        fixture.Tcp.With(Fixture.FirstPid);
        fixture.Web.With(Fixture.FirstPid, "192.0.2.10");
        if (cardAdded) fixture.Adapters.Add("accel", "198.18.0.1");
        else fixture.Adapters.Replace("virtual", "10.24.0.4");
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        foreach (var now in new long[] { 2_100, 17_100, 40_000, 61_000, 120_000, 200_000 })
        {
            fixture.Tick(now);
            Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
        }

        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        if (cardAdded)
        {
            Assert.Single(fixture.Sources);
            Assert.Equal(0, original.Inner.StopCount);
            Assert.Equal(new[] { "wifi", "accel" }, opened);
        }
        else
        {
            Assert.Equal(2, fixture.Sources.Count);
            Assert.Equal(new[] { "10.24.0.4" }, Assert.Single(fixture.Plan.Bindings,
                binding => binding.AdapterId == "virtual").LocalAddresses.Select(address => address.ToString()));
        }
    }

    /// <summary>
    /// Owner 2026-12-03. The player turns on an accelerator or 梯子 after logging in: its card comes up,
    /// and the game may already hold a connection over it. The session that is decoding the game takes
    /// the card in place instead of being replaced, so the connection it was decoding keeps decoding and
    /// nothing in flight is closed; no recovery episode starts. A connection already open over the new
    /// card had its handshake missed: it counts with those held at start, so while it is in use the
    /// player is told to log in again.
    /// </summary>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ADecodingSessionTakesACardThatComesUpInsteadOfBeingReplaced(bool gameAlreadyUsesTheCard)
    {
        using var fixture = new Fixture();
        var opened = new List<string>();
        fixture.NativeReaders = binding => new ScriptedNativeReader(() => opened.Add(binding.AdapterId));
        fixture.Start();
        var original = fixture.Source;
        original.Inner.PushOpcode(0x142);

        fixture.Adapters.Add("accel", "198.18.0.1");
        if (gameAlreadyUsesTheCard)
        {
            fixture.Tcp.With(Fixture.FirstPid, "192.0.2.10", "198.18.0.1");
            original.ConnectionsOnAddedPaths = 1;
            original.Inner.IngressCounters = new CaptureIngressCounters(GameConnectionsNow: 2, GameConnectionsReadable: 1);
        }
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(17_100);
        fixture.Tick(40_000);

        Assert.Single(fixture.Sources);
        Assert.Equal(0, original.Inner.StopCount);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.DoesNotContain(fixture.Lifecycle.Events, entry => entry.StartsWith("stopped:", StringComparison.Ordinal));
        Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
        Assert.Equal(new[] { "wifi", "accel" }, opened);
        Assert.Equal(new CapturePathStatus(2, 2, 0, false, false), original.PathStatus);
        Assert.Equal(gameAlreadyUsesTheCard ? 1 : 0, fixture.Status.PreexistingConnections);
        Assert.Equal(gameAlreadyUsesTheCard, fixture.Status.Warnings.Any(warning =>
            warning.Key == CollectorTexts.CaptureWarningPreexisting().Key));
        original.Inner.PushOpcode(0x143);
        Assert.Equal(2, fixture.Status.MessagesDecoded);
    }

    /// <summary>
    /// Owner 2026-12-03. By the time the new card is seen the game has already left every card the
    /// session reads: nothing the session holds can be saved, and an extended session would read
    /// nothing and say nothing. It is replaced as before, and the new session plans the card.
    /// </summary>
    [Fact]
    public void ADecodingSessionWhoseGameAlreadyLeftEveryReadCardIsReplacedNotExtended()
    {
        using var fixture = new Fixture();
        fixture.NativeReaders = _ => new ScriptedNativeReader(() => { });
        fixture.Start();
        var original = fixture.Source;
        original.Inner.PushOpcode(0x142);

        fixture.Adapters.Add("accel", "198.18.0.1");
        fixture.Tcp.With(Fixture.FirstPid, "198.18.0.1");
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        Assert.Equal(1, original.Inner.StopCount);
        Assert.Equal(1, original.PathStatus.CandidateInterfaces);
        Assert.Equal(2, fixture.Sources.Count);
        Assert.Contains(fixture.Plan.Bindings, binding => binding.AdapterId == "accel");
    }

    /// <summary>
    /// Owner 2026-12-03. Only a session that has decoded the game has something to keep. One that has
    /// not is still replaced when the game moves onto a card it does not plan, as before.
    /// </summary>
    [Fact]
    public void ASessionThatNeverDecodedTheGameIsStillReplacedForACardThatComesUp()
    {
        using var fixture = new Fixture();
        fixture.NativeReaders = _ => new ScriptedNativeReader(() => { });
        fixture.Start();
        var original = fixture.Source;

        fixture.Adapters.Add("accel", "198.18.0.1");
        fixture.Tcp.With(Fixture.FirstPid, "198.18.0.1");
        fixture.Notify(100);
        fixture.Tick(2_100);
        fixture.Tick(2_100);

        Assert.Equal(1, original.Inner.StopCount);
        Assert.Equal(2, fixture.Sources.Count);
        Assert.Contains(fixture.Plan.Bindings, binding => binding.AdapterId == "accel");
    }

    /// <summary>
    /// Owner 2026-12-03. Npcap lists a card that has just come up a moment later. The decoding session
    /// does not plan it as a closed path then: the next inspection offers it again and it opens beside
    /// the others, still without a replacement.
    /// </summary>
    [Fact]
    public void ACardNpcapDoesNotYetListJoinsTheDecodingSessionAtALaterInspection()
    {
        using var fixture = new Fixture();
        var listed = false;
        fixture.NativeReaders = binding => new ScriptedNativeReader(() =>
        {
            if (binding.AdapterId == "accel" && !listed) throw NpcapPacketReader.AdapterListChanged("accel");
        });
        fixture.Start();
        var original = fixture.Source;
        original.Inner.PushOpcode(0x142);

        fixture.Adapters.Add("accel", "198.18.0.1");
        fixture.Notify(100);
        fixture.Tick(2_100);

        Assert.Equal(new CapturePathStatus(1, 1, 0, false, false), original.PathStatus);

        listed = true;
        fixture.Tick(17_100);

        Assert.Single(fixture.Sources);
        Assert.Equal(0, original.Inner.StopCount);
        Assert.Equal(new CapturePathStatus(2, 2, 0, false, false), original.PathStatus);
    }

    /// <summary>
    /// Owner 2026-12-03. 「重新检测网卡」 used to list the cards and nothing else, so after the recovery
    /// ran out it changed nothing. It now arms the recovery again: a planned card that could not be
    /// opened is retried at once with a fresh budget, where a network notification alone retries nothing.
    /// </summary>
    [Fact]
    public void ARescanAfterRecoveryRanOutRetriesTheCardThatCouldNotBeOpened()
    {
        using var fixture = new Fixture();
        fixture.Start();
        fixture.Source.OpenFailures = 1;
        fixture.NewSourceOpenFailures = 1;
        fixture.Source.Inner.IngressCounters = new CaptureIngressCounters(RawPackets: 900, UnconfirmedTuples: 4);
        foreach (var now in new long[] { 61_000, 61_000, 91_000, 91_000, 121_000, 121_000, 181_000 }) fixture.Tick(now);
        Assert.Equal(PathRecoveryState.Failed, fixture.Status.PathRecovery.State);
        fixture.Notify(200_000);
        fixture.Tick(202_000);
        Assert.Equal(4, fixture.Sources.Count);

        fixture.Controller.RescanNetworkPaths();
        fixture.Tick(203_000);
        fixture.Tick(203_000);

        Assert.Equal(5, fixture.Sources.Count);
        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        AssertRecovering(fixture.Status, 1);
    }

    /// <summary>
    /// Owner 2026-12-03. With no unopened card a rescan has nothing to retry: re-arming the recovery
    /// would only swap "log in again" for "searching" for two minutes. The exhausted recovery and its
    /// hint stay as they are.
    /// </summary>
    [Fact]
    public void ARescanLeavesARecoveryNoUnopenedCardCanEndAsItIs()
    {
        using var fixture = new Fixture();
        fixture.Start();
        fixture.ExhaustSilentRecovery();
        var failed = fixture.Status;
        Assert.Equal(PathRecoveryState.Failed, failed.PathRecovery.State);

        fixture.Controller.RescanNetworkPaths();
        fixture.Tick(167_000);
        fixture.Tick(170_000);

        Assert.Equal(PathRecoveryState.Failed, fixture.Status.PathRecovery.State);
        Assert.Equal(failed.Hint, fixture.Status.Hint);
        Assert.Single(fixture.Sources);
    }

    /// <summary>
    /// Owner 2026-12-03. After its quick retries, a start waiting for a card Npcap does not list waits
    /// thirty seconds between tries; a rescan tries at the next poll.
    /// </summary>
    [Fact]
    public void ARescanWhileIdleTriesTheStartAtTheNextPoll()
    {
        using var fixture = new Fixture();
        fixture.Adapters.Add("accel", "10.24.0.2");
        fixture.Adapters.Route("accel");
        fixture.Tcp.With(Fixture.FirstPid);
        var listed = false;
        fixture.NativeReaders = binding => new ScriptedNativeReader(() =>
        {
            if (binding.AdapterId == "accel" && !listed) throw NpcapPacketReader.AdapterListChanged("accel");
        });
        for (var tick = 1; tick <= CaptureController.AdapterMissingQuickRetries + 1; tick++) fixture.Tick(tick * 1_000);
        var attempts = fixture.FactoryAttempts;
        listed = true;
        fixture.Tick(10_000);
        Assert.Equal(attempts, fixture.FactoryAttempts);
        Assert.Equal(CaptureControllerState.Idle, fixture.Controller.State);

        fixture.Controller.RescanNetworkPaths();
        fixture.Tick(11_000);

        Assert.Equal(CaptureControllerState.Running, fixture.Controller.State);
        Assert.Equal("accel", fixture.Status.AdapterId);
    }

    /// <summary>
    /// Owner 2026-12-03. A rescan tears nothing down: a session that reads the game, or one the player
    /// started on a card of their choosing, is left exactly as it was.
    /// </summary>
    [Theory]
    [InlineData(null)]
    [InlineData("wifi")]
    public void ARescanLeavesAReadingOrHandPickedSessionAlone(string? adapterId)
    {
        using var fixture = new Fixture();
        fixture.Start(adapterId);
        fixture.Source.Inner.PushOpcode(0x142);

        fixture.Controller.RescanNetworkPaths();
        fixture.Tick(1_000);
        fixture.Tick(2_100);
        fixture.Tick(17_100);

        Assert.Single(fixture.Sources);
        Assert.Equal(0, fixture.Source.Inner.StopCount);
        Assert.Equal(PathRecoverySnapshot.None, fixture.Status.PathRecovery);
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
