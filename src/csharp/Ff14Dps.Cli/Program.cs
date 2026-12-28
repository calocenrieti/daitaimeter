using System.Globalization;
using Ff14Dps.LogProcessing;

if (args.Length == 0 || args[0] is "-h" or "--help")
{
    Console.Error.WriteLine("usage: Ff14Dps.Cli <replay.jsonl> [options]");
    Console.Error.WriteLine();
    Console.Error.WriteLine("  <replay.jsonl>       log_worker が書き出した JSONL");
    Console.Error.WriteLine("  --window <sec>       直近 N 秒の DPS も表示する");
    Console.Error.WriteLine("  --unparsed           解釈できなかった行を表示する");
    Console.Error.WriteLine("  --idle <sec>         戦闘終了とみなす無通信時間 (既定 30 秒)");
    Console.Error.WriteLine("  --pet <pet>=<owner>  ペットと持ち主を対応づける (複数指定可)");
    Console.Error.WriteLine("  --default-pets       標準的なペット名を持ち主不明として登録する");
    Console.Error.WriteLine("  --no-encounters      戦闘ごとの内訳を表示しない");
    return args.Length == 0 ? 1 : 0;
}

var path = args[0];
if (!File.Exists(path))
{
    Console.Error.WriteLine($"file not found: {path}");
    return 1;
}

double? windowSeconds = null;
var showUnparsed = false;
var showEncounters = true;
var useDefaultPets = false;
var idleSeconds = EncounterTracker.DefaultIdleTimeoutMs / 1000.0;
var petPairs = new List<(string Pet, string Owner)>();

for (var i = 1; i < args.Length; i++)
{
    switch (args[i])
    {
        case "--window" when i + 1 < args.Length:
            windowSeconds = double.Parse(args[++i], CultureInfo.InvariantCulture);
            break;
        case "--idle" when i + 1 < args.Length:
            idleSeconds = double.Parse(args[++i], CultureInfo.InvariantCulture);
            break;
        case "--pet" when i + 1 < args.Length:
            var pair = args[++i];
            var separator = pair.IndexOf('=');
            if (separator <= 0 || separator == pair.Length - 1)
            {
                Console.Error.WriteLine($"--pet expects <pet>=<owner>: {pair}");
                return 1;
            }

            petPairs.Add((pair[..separator], pair[(separator + 1)..]));
            break;
        case "--unparsed":
            showUnparsed = true;
            break;
        case "--default-pets":
            useDefaultPets = true;
            break;
        case "--no-encounters":
            showEncounters = false;
            break;
        default:
            Console.Error.WriteLine($"unknown argument: {args[i]}");
            return 1;
    }
}

var parser = new BattleLogParser();
var tracker = new EncounterTracker((long)(idleSeconds * 1000));
var unparsed = new List<string>();
var recordCount = 0;
var eventCount = 0;
var lastTimestampMs = 0L;

if (useDefaultPets)
{
    foreach (var name in PetRegistry.CreateWithDefaultPets().PetNames)
    {
        tracker.Pets.RegisterUnknown(name);
    }
}

foreach (var (pet, owner) in petPairs)
{
    tracker.Pets.Register(pet, owner);
}

foreach (var record in LogRecordReader.ReadFile(path))
{
    recordCount++;
    lastTimestampMs = record.CaptureTimeMs;

    var result = parser.ParseDetailed(record);
    if (result.Kind == LogLineKind.Unparsed)
    {
        unparsed.Add(record.Text);
    }

    foreach (var combatEvent in result.Events)
    {
        eventCount++;
        tracker.Add(combatEvent);
    }
}

tracker.Update(lastTimestampMs);
tracker.Finish();

Console.WriteLine($"file        : {path}");
Console.WriteLine($"records     : {recordCount}");
Console.WriteLine($"events      : {eventCount}");
Console.WriteLine($"damage hits : {tracker.Aggregator.DamageCount}");
Console.WriteLine($"declarations: {parser.ActionDeclarationCount}");
Console.WriteLine($"unparsed    : {unparsed.Count}");
Console.WriteLine($"encounters  : {tracker.Completed.Count}");
Console.WriteLine();

PrintSnapshot("total", tracker.Aggregator.Snapshot());

if (showEncounters)
{
    foreach (var encounter in tracker.Completed)
    {
        Console.WriteLine();
        PrintSnapshot($"encounter #{encounter.Id} ({encounter.DurationSeconds:0.0}s)", encounter.Snapshot);
    }
}

if (windowSeconds is { } seconds)
{
    Console.WriteLine();
    PrintSnapshot($"last {seconds:0.#}s", tracker.Aggregator.SnapshotWindow(lastTimestampMs, (long)(seconds * 1000)));
}

if (showUnparsed && unparsed.Count > 0)
{
    Console.WriteLine();
    Console.WriteLine("unparsed lines:");
    for (var i = 0; i < unparsed.Count; i++)
    {
        Console.WriteLine($"  [{i + 1}] {unparsed[i]}");
    }
}

return 0;

static void PrintSnapshot(string title, DpsSnapshot snapshot)
{
    Console.WriteLine($"[{title}] duration {snapshot.DurationSeconds:0.0}s  total {snapshot.TotalDamage:N0}  dps {snapshot.TotalDps:N1}");

    if (snapshot.Actors.Count == 0)
    {
        Console.WriteLine("  (no damage)");
        return;
    }

    Console.WriteLine("    #  actor                          damage        dps   share");
    for (var i = 0; i < snapshot.Actors.Count; i++)
    {
        var actor = snapshot.Actors[i];
        var name = Truncate(actor.DisplayName, 28);
        var marker = actor.IsPet ? " (pet)" : actor.PetDamage > 0 ? $" (pet {actor.PetDamage:N0})" : string.Empty;
        Console.WriteLine(
            $"  {i + 1,3}  {name,-28} {actor.Damage,12:N0} {actor.Dps,10:N1} {actor.Share,7:P1}{marker}");
    }
}

static string Truncate(string value, int max) =>
    value.Length <= max ? value : value[..(max - 1)] + "…";