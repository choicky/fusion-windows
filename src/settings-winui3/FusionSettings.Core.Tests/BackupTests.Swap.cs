using System;
using System.IO;
using System.Linq;
using Fusion.Settings.Backup;
using static Fusion.Settings.Tests.Harness;

namespace Fusion.Settings.Tests;

internal static partial class BackupTests
{
    private sealed class FakeHost : IBackupHost
    {
        internal int Stops;
        internal int Starts;
        internal bool RefuseStop;
        internal Startup NextStart = Startup.Healthy;
        internal bool Alive = true;
        internal bool Unhealthy;
        internal bool ExitOnRefusal;
        public bool Healthy() => Alive && !Unhealthy;
        public bool Stop(bool allowAbsent)
        {
            Stops++;
            if (RefuseStop || !Alive && !allowAbsent)
            {
                if (ExitOnRefusal)
                    Alive = false;
                return false;
            }
            Alive = false;
            return true;
        }

        public Startup Start()
        {
            Starts++;
            if (Alive)
                return Startup.AlreadyRunning;
            Alive = true;
            var result = NextStart;
            NextStart = Startup.Healthy;
            return result;
        }
    }

    private sealed class Interruption : Exception { }

    private static void SwapTests()
    {
        Section("Stop, automatic backup, rename, rollback and recovery");
        string temp = Directory.CreateTempSubdirectory("fusion-swap-").FullName;
        try
        {
            var baseline = Seed(Path.Combine(temp, "source"));
            string fresh = Path.Combine(temp, "fresh");
            Directory.CreateDirectory(Path.Combine(fresh, "data/quickphrase.d"));
            File.WriteAllText(Path.Combine(fresh, PersonalFiles.Sets, "new.mb"), "extra value");
            Directory.CreateDirectory(Path.Combine(fresh, "config/fcitx5"));
            File.WriteAllText(Path.Combine(fresh, "config/fcitx5/config"), "a=c");
            var next = PersonalArchive.Capture(fresh, Version, []);
            string root = Path.Combine(temp, "current");
            string backups = Path.Combine(temp, "copies");
            var host = new FakeHost();
            var journal = new RestoreJournal(root, backups, Version);
            BackupOperation Session(Action<string>? step = null) => new(root, backups, Version, host, step);
            void Reset()
            {
                if (Directory.Exists(root))
                    Directory.Delete(root, true);
                Seed(root);
                host = new FakeHost();
            }
            bool Original()
            {
                var actual = PersonalArchive.Capture(root, Version, Catalog);
                return actual.Files.Count == baseline.Files.Count &&
                    baseline.Files.All(p => actual.Files.TryGetValue(p.Key, out var bytes) && bytes.SequenceEqual(p.Value));
            }

            Reset();
            string manual = Path.Combine(temp, "manual.zip");
            host.RefuseStop = true;
            Check(Session().Export(manual, Catalog).Status == Outcome.StopFailedRunning && !File.Exists(manual),
                "no export on stop failure");
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.StopFailedRunning && Original()
                && !Directory.Exists(backups) && host.Starts == 2, "refused stop writes nothing and checks for restart");
            foreach (bool export in new[] { true, false })
            {
                foreach (var (scenario, state, expected) in new[]
                {
                    ("nonzero exit", Startup.Healthy, Outcome.StopFailedRestarted),
                    ("exit after deadline", Startup.Healthy, Outcome.StopFailedRestarted),
                    ("task not ready", Startup.Failed, Outcome.StopFailedStopped),
                    ("worker gone after signal", Startup.Unknown, Outcome.StopFailedStopped),
                })
                {
                    host = new FakeHost { RefuseStop = true, ExitOnRefusal = true, NextStart = state };
                    var failure = export ? Session().Export(manual, Catalog) :
                        Session().Restore(next, Groups.Both, Catalog);
                    Check(failure.Status == expected && host.Starts == 1 && host.Stops == 1 && Original() &&
                        !File.Exists(manual) && !journal.HasPending, scenario + (export ? " backup" : " restore"));
                }
            }
            host = new FakeHost();
            Check(Session().Export(manual, Catalog).Status == Outcome.Done && host.Alive, "backup restarts");
            using (var file = File.OpenRead(manual))
                CheckSame(baseline, PersonalArchive.Read(file, Version));
            Check(Session().Export(manual, Catalog).Status == Outcome.FileFailed && host.Alive,
                "failure to save restarts without overwriting existing archive");

            int steps = 0;
            foreach (var groups in new[] { Groups.Settings, Groups.Words, Groups.Both })
            {
                Reset();
                steps = 0;
                var result = Session(_ =>
                {
                    if (host.Alive)
                        throw new InvalidOperationException("write while Host alive");
                    steps++;
                }).Restore(next, groups, Catalog);
                Check(result.Status == Outcome.Done && host.Alive && !journal.HasPending, "healthy restart");
                using (var file = File.OpenRead(result.AutomaticCopy!))
                    CheckSame(baseline, PersonalArchive.Read(file, Version));
                var actual = PersonalArchive.Capture(root, Version, []);
                var expected = baseline.Files.Where(pair => (PersonalFiles.Resolve(pair.Key).Group & groups) == 0)
                    .Concat(next.Files.Where(pair => (PersonalFiles.Resolve(pair.Key).Group & groups) != 0)).ToArray();
                Check(actual.Files.Count == expected.Length &&
                    expected.All(pair => actual.Files[pair.Key].SequenceEqual(pair.Value)), "whole selected group only");
                Check(actual.Files.ContainsKey("config/fcitx5/conf/chttrans.conf") == (groups == Groups.Words),
                    "older backup without conversion resets it only when restoring settings");
                Check(File.Exists(Path.Combine(root, "pinyin/dictionaries/local.dict")), "dictionary left in place");
            }

            Check(steps == 20, "automatic copy, publication, two staged files and sixteen renames including chttrans");
            string unrelated = Path.Combine(backups, "unrelated.zip");
            File.WriteAllText(unrelated, "untouched");
            for (int position = 1; position <= steps; position++)
            {
                Reset();
                int index = 0;
                var result = Session(_ =>
                {
                    if (++index == position)
                        throw new IOException();
                }).Restore(next, Groups.Both, Catalog);
                Check(result.Status == (position == 1 ? Outcome.FileFailed : Outcome.RolledBack) &&
                    Original() && !journal.HasPending && host.Alive, "injected failure " + position);

                Reset();
                index = 0;
                Throws<Interruption>(() => Session(_ =>
                {
                    if (++index == position)
                        throw new Interruption();
                }).Restore(next, Groups.Both, Catalog), "interrupt " + position);
                if (position > 1)
                {
                    Check(!journal.CanKeep(), "no keep on interrupted forward swap");
                    Check(journal.HasPending && Session().Restore(next, Groups.Settings, Catalog).Status ==
                        Outcome.Pending, "pending blocks another swap " + position);
                    Check(Session().Recover().Status == Outcome.RolledBack && host.Alive, "resume " + position);
                }
                Check(Original() && !journal.HasPending, "exact pre-image " + position);
            }
            Reset();
            host.NextStart = Startup.Failed;
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.RolledBack &&
                Original() && host.Stops == 2 && host.Starts == 2, "unhealthy replacement stopped before rollback");
            Reset();
            host.NextStart = Startup.Unknown;
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.Pending && journal.HasPending &&
                !Original() && host.Stops == 1, "unknown startup defers rollback");
            Check(Session().CanKeep(), "late healthy start offers keep");
            host.Unhealthy = true;
            Check(Session().Keep().Status == Outcome.Pending && journal.HasPending,
                "recheck health before keeping");
            host.Unhealthy = false;
            Check(Session().Keep().Status == Outcome.Kept && !journal.HasPending && !Original(),
                "keep retires record without reverting files");
            Reset();
            host.NextStart = Startup.Unknown;
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.Pending,
                "second uncertain startup");
            host.RefuseStop = true;
            Check(Session().Recover().Status == Outcome.Pending && !Original(), "no rollback under a live writer");
            host.RefuseStop = false;
            for (int position = 1; position <= 29; position++)
            {
                if (position > 1)
                {
                    host.NextStart = Startup.Unknown;
                    Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.Pending,
                        "pending before rollback");
                }
                int index = 0;
                Throws<Interruption>(() => Session(_ =>
                {
                    if (++index == position)
                        throw new Interruption();
                }).Recover(), "interrupted rollback " + position);
                Check(!journal.CanKeep(), "no keep after interrupted rollback");
                Check(Session().Recover().Status == Outcome.RolledBack && Original(),
                    "idempotent rollback " + position);
            }
            foreach (var name in baseline.Files.Keys)
            {
                Reset();
                string path = PersonalFiles.Target(root, name);
                byte[] damaged = [0xff, 0x00, 0x7e];
                File.WriteAllBytes(path, damaged);
                var manualFailure = Session().Export(Path.Combine(temp, "broken.zip"), Catalog);
                Check(manualFailure.Status == Outcome.InvalidFile && !string.IsNullOrEmpty(manualFailure.FileKind),
                    "manual backup identifies file kind");
                var repaired = Session().Restore(baseline, Groups.Both, Catalog);
                Check(repaired.Status == Outcome.Done && Original(), "repair damaged file");
                using (var input = File.OpenRead(repaired.AutomaticCopy!))
                {
                    var raw = PersonalArchive.Read(input, "0.1.0", undo: true);
                    Check(raw.Files[name].SequenceEqual(damaged), "raw undo survives version change");
                    Check(Session().Restore(raw, Groups.Both, Catalog).Status == Outcome.Done &&
                        File.ReadAllBytes(path).SequenceEqual(damaged), "undo preserves exact damaged bytes");
                }
                host.NextStart = Startup.Failed;
                Check(Session().Restore(baseline, Groups.Both, Catalog).Status == Outcome.RolledBack &&
                    File.ReadAllBytes(path).SequenceEqual(damaged), "automatic rollback preserves damaged bytes");
            }
            Reset();
            using (var large = File.Create(PersonalFiles.Target(root, PersonalFiles.History)))
                large.SetLength(PersonalArchive.FileLimit + 1);
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.TooLarge &&
                !journal.HasPending && host.Alive, "oversized automatic copy fails explicitly");
            Reset();
            host.NextStart = Startup.Unknown;
            var timeout = Session().Restore(next, Groups.Both, Catalog);
            File.AppendAllText(timeout.AutomaticCopy!, "damaged");
            Check(Session().Recover().Status == Outcome.PendingStopped && !host.Alive && journal.HasPending,
                "bad automatic digest blocks rollback and reports stopped");
            Check(Directory.GetFiles(backups, "Fusion-auto-*.zip").Length == 3 && File.Exists(unrelated),
                "three automatic archives retained, unrelated file untouched");
        }
        finally { Directory.Delete(temp, true); }
    }
}
