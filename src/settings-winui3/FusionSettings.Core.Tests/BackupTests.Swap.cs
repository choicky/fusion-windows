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
        public bool Stop(bool allowAbsent)
        {
            Stops++;
            if (RefuseStop || !Alive && !allowAbsent)
                return false;
            Alive = false;
            return true;
        }

        public Startup Start()
        {
            Starts++;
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
            Check(Session().Export(manual, Catalog).Status == Outcome.StopFailed && !File.Exists(manual),
                "no export on stop failure");
            Check(Session().Restore(next, Groups.Both, Catalog).Status == Outcome.StopFailed && Original()
                && !Directory.Exists(backups) && host.Starts == 0, "refused stop writes nothing");
            host.RefuseStop = false;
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
                Check(File.Exists(Path.Combine(root, "pinyin/dictionaries/local.dict")), "dictionary left in place");
            }

            Check(steps == 19, "automatic copy, publication, two staged files and fifteen renames");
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
                Check(Session().Recover().Status == Outcome.RolledBack && Original(),
                    "idempotent rollback " + position);
            }
            Check(Directory.GetFiles(backups, "Fusion-auto-*.zip").Length == 3 && File.Exists(unrelated),
                "three automatic archives retained, unrelated file untouched");
        }
        finally { Directory.Delete(temp, true); }
    }
}
