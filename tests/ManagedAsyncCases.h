#pragma once

// Each case owns a separate module generation. Begin starts work synchronously,
// Result checks observable state after each engine tick (1 = expected, 0 = pending).
struct ManagedAsyncCase {
    const char *name;
    const char *code;
    int ticks;
    bool ownerFailed = false;
    bool rejectBegin = false;
};

constexpr ManagedAsyncCase kManagedCases[] = {
    {"NullRace", R"(
        AsyncTask<void>@ race, waiter;
        void Wait() { Await(race); }
        void Begin() {
            array<AsyncTask<void>@> children(2);
            @race = Async::Race(children);
            @waiter = Async::Spawn(AsyncVoidFunc(Wait));
        }
        int Result() { return race.IsFailed() && waiter.IsFailed() ? 1 : 0; }
    )", 3},
    {"MixedNullRace", R"(
        AsyncTask<void>@ race;
        void Begin() {
            array<AsyncTask<void>@> children = {null, Async::Delay(1)};
            @race = Async::Race(children);
        }
        int Result() { return race.IsCompleted() ? 1 : 0; }
    )", 3},
    {"AwaitWrongHandle", R"(
        AsyncTask<void>@ reader;
        int Number() { return 17; }
        void Read() {
            AsyncTask<int>@ task = Async::Spawn(AsyncIntFunc(Number));
            array<int>@ output;
            Await(@task, @output);
        }
        void Begin() { @reader = Async::Spawn(AsyncVoidFunc(Read)); }
        int Result() { return reader.IsFailed() ? 1 : 0; }
    )", 4},
    {"BeforeGate", R"(
        void Begin() { Async::Delay(1); }
    )", 0, false, true},
    {"CancelledByPeer", R"(
        AsyncTask<void>@ target;
        void Work() { Await(Async::Delay(20)); }
        void Peer() { target.Cancel(); }
        void Begin() {
            @target = Async::Spawn(AsyncVoidFunc(Work));
            target.FailOwner();
            Async::Spawn(AsyncVoidFunc(Peer));
        }
        int Result() { return target.IsCancelled() ? 1 : 0; }
    )", 3},
    {"SelfCancel", R"(
        AsyncTask<void>@ self;
        void Work() { self.Cancel(); }
        void Begin() {
            @self = Async::Spawn(AsyncVoidFunc(Work));
            self.FailOwner();
        }
        int Result() { return self.IsCancelled() ? 1 : 0; }
    )", 2},
    {"CatchSelf", R"(
        AsyncTask<void>@ self;
        void Loop() { try { Await(self); } catch { return; } }
        void Begin() { @self = Async::Spawn(AsyncVoidFunc(Loop)); self.FailOwner(); }
        int Result() { return self.IsFailed() ? 1 : 0; }
    )", 2, true},
    {"ImmediateFailure", R"(
        AsyncTask<void>@ child, parent;
        void Call() { try { Await(child); } catch { return; } }
        void Begin() {
            array<AsyncTask<void>@> empty;
            @child = Async::Any(empty);
            @parent = Async::Spawn(AsyncVoidFunc(Call));
            parent.FailOwner();
        }
        int Result() { return parent.IsFailed() ? 1 : 0; }
    )", 3, true},
    {"DeferredFailure", R"(
        AsyncTask<void>@ child, parent;
        void Call() { try { Await(child); } catch { return; } }
        void Begin() {
            @parent = Async::Spawn(AsyncVoidFunc(Call));
            parent.FailOwner();
            array<AsyncTask<void>@> empty;
            @child = Async::Any(empty);
        }
        int Result() { return parent.IsFailed() ? 1 : 0; }
    )", 3, true},
    {"RaceControl", R"(
        AsyncTask<void>@ wait, boom, race;
        void Boom() { Await(wait); int zero = 0; int value = 3 / zero; }
        void Begin() {
            @wait = Async::Delay(2);
            @boom = Async::Spawn(AsyncVoidFunc(Boom));
            array<AsyncTask<void>@> group = {boom, wait};
            @race = Async::Race(group);
            race.FailOwner();
        }
        int Result() {
            return boom.IsFailed() && wait.IsCompleted() && race.IsFailed() ? 1 : 0;
        }
    )", 2, true},
    {"TieRotation", R"(
        AsyncTask<void>@ wait, boom, race;
        void Boom() { Await(wait); int zero = 0; int value = 3 / zero; }
        void Idle() { Await(wait); }
        void Begin() {
            @wait = Async::Delay(2);
            @boom = Async::Spawn(AsyncVoidFunc(Boom));
            // Force the next round to visit the aggregate before input 0.
            for (int i = 0; i < 63; ++i) Async::Spawn(AsyncVoidFunc(Idle));
            array<AsyncTask<void>@> group = {boom, wait};
            @race = Async::Race(group);
            race.FailOwner();
        }
        int Result() {
            return boom.IsFailed() && wait.IsCompleted() && race.IsFailed() ? 1 : 0;
        }
    )", 2, true},
    {"AnyControl", R"(
        AsyncTask<void>@ wait;
        AsyncTask<int>@ first, second, chosen;
        int winner = 0;
        int A() { Await(wait); return 41; }
        int B() { Await(wait); return 42; }
        void Read() { Await(chosen, winner); }
        void Begin() {
            @wait = Async::Delay(2);
            @first = Async::Spawn(AsyncIntFunc(A));
            @second = Async::Spawn(AsyncIntFunc(B));
            array<AsyncTask<int>@> group = {first, second};
            Async::Any(group, @chosen);
            Async::Spawn(AsyncVoidFunc(Read));
        }
        int tick = 0;
        int Result() {
            if (++tick == 2 && (!first.IsCompleted() || !second.IsCompleted() || !chosen.IsCompleted())) return -1;
            return winner == 41 ? 1 : 0;
        }
    )", 3},
    {"TieAny", R"(
        AsyncTask<void>@ wait;
        AsyncTask<int>@ first, second, chosen;
        int winner = 0;
        int A() { Await(wait); return 41; }
        int B() { Await(wait); return 42; }
        void Read() { Await(chosen, winner); }
        void Idle() { Await(wait); }
        void Begin() {
            @wait = Async::Delay(2);
            @first = Async::Spawn(AsyncIntFunc(A));
            // Force the next round to visit the aggregate before input 0.
            for (int i = 0; i < 63; ++i) Async::Spawn(AsyncVoidFunc(Idle));
            @second = Async::Spawn(AsyncIntFunc(B));
            array<AsyncTask<int>@> group = {first, second};
            Async::Any(group, @chosen);
            Async::Spawn(AsyncVoidFunc(Read));
        }
        int tick = 0;
        int Result() {
            if (++tick == 2 && (!first.IsCompleted() || !second.IsCompleted() || !chosen.IsCompleted())) return -1;
            return winner == 41 ? 1 : 0;
        }
    )", 3},
    {"RaceOrder", R"(
        AsyncTask<void>@ race;
        void Begin() {
            AsyncTask<void>@ a = Async::Delay(1);
            AsyncTask<void>@ b = Async::Delay(100);
            array<AsyncTask<void>@> group = {a,b};
            @race = Async::Race(group);
            race.FailOwner();
            b.Cancel();
        }
        int Result() { return race.IsCancelled() ? 1 : 0; }
    )", 2},
    {"FrameRace", R"(
        AsyncTask<void>@ race;
        void Begin() {
            AsyncTask<void>@ a = Async::Delay(2);
            array<AsyncTask<void>@> empty;
            AsyncTask<void>@ b = Async::Any(empty);
            // Exhaust the 64 dispatches before the aggregate is visited.
            for (int i=0; i<62; i++) Async::Delay(30);
            array<AsyncTask<void>@> group = {a,b};
            @race = Async::Race(group);
            race.FailOwner();
        }
        int Result() { return race.IsFailed() ? 1 : 0; }
    )", 5, true},
    {"FrameRaceScriptBudget", R"(
        AsyncTask<void>@ race, wait;
        void Idle() { Await(wait); }
        void Begin() {
            @wait = Async::Delay(2);
            array<AsyncTask<void>@> empty;
            AsyncTask<void>@ b = Async::Any(empty);
            // Exhaust the 64 dispatches before the aggregate is visited.
            for (int i=0; i<63; i++) Async::Spawn(AsyncVoidFunc(Idle));
            array<AsyncTask<void>@> group = {wait,b};
            @race = Async::Race(group);
            race.FailOwner();
        }
        int Result() { return race.IsFailed() ? 1 : 0; }
    )", 5, true},
    {"FrameAny", R"(
        AsyncTask<int>@ task;
        int First() { return 41; }
        int Second() { return 42; }
        int value = 0;
        void Read() { Await(task, value); }
        void Begin() {
            AsyncTask<int>@ a = Async::Spawn(AsyncIntFunc(First));
            AsyncTask<int>@ b = Async::Spawn(AsyncIntFunc(Second));
            array<AsyncTask<int>@> group = {b,a};
            Async::Any(group, @task);
            Async::Spawn(AsyncVoidFunc(Read));
        }
        int Result() { return value == 42 ? 1 : 0; }
    )", 4},
    {"AnyDelayed", R"(
        AsyncTask<int>@ task, a, b;
        AsyncTask<void>@ wait;
        int First() { return 41; }
        int Second() { Await(wait); return 42; }
        int value = 0;
        void Read() { Await(task, value); }
        void Begin() {
            @wait = Async::Delay(2);
            @b = Async::Spawn(AsyncIntFunc(Second));
            @a = Async::Spawn(AsyncIntFunc(First));
            Async::Spawn(AsyncVoidFunc(Read));
            for (int i=0; i<60; i++) Async::Delay(30);
            array<AsyncTask<int>@> group = {b,a};
            Async::Any(group, @task);
        }
        int Result() { return value == 41 && b.IsCompleted() ? 1 : 0; }
    )", 6},
    {"AnyDelayedScriptBudget", R"(
        AsyncTask<int>@ task, a, b;
        AsyncTask<void>@ wait;
        int First() { return 41; }
        int Second() { Await(wait); return 42; }
        int value = 0;
        void Read() { Await(task, value); }
        void Idle() { Await(wait); }
        void Begin() {
            @wait = Async::Delay(2);
            @b = Async::Spawn(AsyncIntFunc(Second));
            @a = Async::Spawn(AsyncIntFunc(First));
            Async::Spawn(AsyncVoidFunc(Read));
            for (int i=0; i<61; i++) Async::Spawn(AsyncVoidFunc(Idle));
            array<AsyncTask<int>@> group = {b,a};
            Async::Any(group, @task);
        }
        int Result() { return value == 41 && b.IsCompleted() ? 1 : 0; }
    )", 6},
    {"RepeatAll", R"(
        AsyncTask<array<int>@>@ all;
        int First() { return 41; }
        int Second() { return 42; }
        array<int>@ values;
        void Read() { Await(@all, @values); }
        void Begin() {
            AsyncTask<int>@ a = Async::Spawn(AsyncIntFunc(First));
            AsyncTask<int>@ b = Async::Spawn(AsyncIntFunc(Second));
            array<AsyncTask<int>@> group = {b,a,b};
            Async::All(group, @all);
            Async::Spawn(AsyncVoidFunc(Read));
        }
        int Result() {
            return values !is null && values.length()==3 && values[0]==42 &&
                   values[1]==41 && values[2]==42 ? 1 : 0;
        }
    )", 4},
    {"DelayBudget", R"(
        AsyncTask<void>@ a, b;
        int tick = 0;
        void Begin() {
            @a = Async::Delay(3);
            for(int i=0; i<127; i++) Async::Delay(30);
            @b = Async::Delay(3);
        }
        int Result() {
            ++tick;
            return a.IsCompleted() == (tick>=3) && b.IsCompleted() == (tick>=3) ? 1 : -1;
        }
    )", 4},
    {"CancelChain", R"(
        AsyncTask<void>@ a, b;
        void Call() { Await(a); }
        void Begin() {
            @a = Async::Delay(100);
            a.Cancel();
            @b = Async::Spawn(AsyncVoidFunc(Call));
            b.FailOwner();
        }
        int Result() { return b.IsCancelled() ? 1 : 0; }
    )", 3},
    {"AwaitSyncDone", R"(
        void Begin() { AsyncTask<void>@ t = Async::Delay(5); t.Cancel(); try { Await(t); } catch {} }
    )", 0, false, true},
    {"AwaitSyncLive", R"(
        void Begin() { try { Await(Async::Delay(5)); } catch {} }
    )", 0, false, true},
    {"WaitBB", R"(
        void Observe(BBTask@ t) { AsyncTask<void>@ work = Async::Wait(t); work.Cancel(); }
        void Begin() { Observe(null); }
    )", 0},
    {"WaitGraph", R"(
        void Observe(GraphTask@ t) { AsyncTask<void>@ work = Async::Wait(t); work.Cancel(); }
        void Begin() { Observe(null); }
    )", 0},
    {"ReplaceBound", "void Begin() {}", 0},
};

// The ordinary component owns a running child BB and a live output watch.
// Advance past the initial Enabled output so both waits stay pending.
constexpr const char *kTaskHostSource = R"(
    BBTask@ bb;
    GraphTask@ graph;
    int updates = 0, baseline = 0, stage = 0;
    class Child {
        void Update(BehaviorFrame@ frame) { ++updates; }
    }
    class Host {
        void Update(BehaviorFrame@ frame) {
            if (stage == 0) {
                BBDecl@ decl = frame.BB().Require("AngelScript/AngelScript Component");
                BBTaskBuilder@ builder = decl.Spawn();
                builder.Set(decl.Pin("Script"), "TaskHost");
                builder.Set(decl.Pin("Class"), "Child");
                @bb = builder.Start();
                if (!bb.Step(frame)) return;
                @graph = bb.Behavior().Watch();
                baseline = updates;
                stage = 1;
            } else if (stage == 1 && Intact() == 1) {
                if (!bb.Step(frame) || updates != baseline + 1) return;
                if (!graph.Step(frame) || graph.Elapsed() <= 0) return;
                if (graph.Cancel() && bb.Destroy()) stage = 2;
            }
        }
    }
    int Intact() {
        return stage == 1 && baseline > 0 && updates == baseline &&
               bb.IsValid() && bb.IsAlive() && !bb.OutputActive(-1) &&
               graph.IsValid() && graph.IsAlive() && graph.Elapsed() == 0 ? 1 : 0;
    }
    int Finished() { return stage == 2 && !bb.IsValid() && !graph.IsValid() ? 1 : 0; }
    int LegacyCancel() {
        AsyncTask<void>@ a = Async::Wait(bb);
        AsyncTask<void>@ b = Async::Wait(graph);
        b.Cancel();
        a.Cancel();
        return b.IsCancelled() && a.IsCancelled() && !bb.IsValid() && !graph.IsValid() ? 1 : 0;
    }
)";

constexpr const char *kObserverSource = R"(
    AsyncTask<void>@ a, b;
    void Observe(BBTask@ bb, GraphTask@ graph) {
        @a = Async::Wait(bb);
        @b = Async::Wait(graph);
    }
    int Observing() { return a.IsRunning() && b.IsRunning() ? 1 : 0; }
    int CancelBoth() {
        a.Cancel();
        b.Cancel();
        return a.IsCancelled() && b.IsCancelled() ? 1 : 0;
    }
)";
