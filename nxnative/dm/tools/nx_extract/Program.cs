// NSP extraction: nx_extract <prod.keys> <base NSP> <update NSP or -> <output dir> [base RomFS dir to compare against] [--manifest]
// Writes <output dir>/ExeFS and <output dir>/RomFS (the merged RomFS when there is an update); with a base RomFS dir, files whose content matches it become APFS clones (no new space).
// --manifest: the RomFS is not written, only a list <output dir>/romfs_manifest.tsv (path, size, first 32 bytes), for surveying a new game (a large game's RomFS is well over 10 GB).
// --verify-romfs <dir>: extract ExeFS only after verifying every byte of an existing RomFS against the input NSP, without making a second game-sized copy.
// A damaged NSP (a file whose data fails the NCA's hash check, e.g. a copy cut short or a broken download) stops the extraction with exit code 3 after listing every damaged file;
//   --allow-damaged writes those files as read instead and only lists them (Super Mario Galaxy's base NSP with 147 MB zeroed: its two prologue WebM movies).
// Integrity failures outside the individual-file handlers (e.g. RomFS metadata) stop immediately with exit code 3 and the LibHac reason, even with --allow-damaged.
// An unreadable NCA header stops with exit code 4, naming the input container and its NCA entry; --allow-damaged does not bypass it.
// Add-on content: nx_extract <prod.keys> --aoc <DLC NSP> <output dir> writes the RomFS of the DLC's data NCA to <output dir> (the packing script puts it at aoc/<index>/, the host mounts it through DM_AOC_DIR).
// System data: nx_extract <prod.keys> --sysdata <firmware dir> <title ID hex> <output dir> writes the RomFS of that title's data NCA, found among the .nca files of a firmware dump
// (a console's NAND SYSTEM Contents/registered, as DBI's MTP mode shows it): Mario Kart 8 Deluxe builds its Mii heads from MiiModel, 0100000000000802.
// System NCAs carry their keys in the key area (no ticket).
// Title keys come from the common tickets (.tik) inside the NSPs, so only prod.keys is needed; key values are never printed.
// The base game may also be a cartridge dump (.xci, Monster Hunter Rise): its secure partition holds the NCAs, which carry their keys in the key area (no ticket).
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using LibHac.Common;
using LibHac.Common.Keys;
using LibHac.Fs;
using LibHac.Fs.Fsa;
using LibHac.FsSystem;
using LibHac.Ncm;
using LibHac.Tools.Ncm;
using LibHac.Spl;
using LibHac.Tools.Fs;
using LibHac.Tools.FsSystem;
using LibHac.Tools.FsSystem.NcaUtils;
using LibHac.Tools.FsSystem.RomFs;
using Path = System.IO.Path;

static class P {
    [DllImport("libc", SetLastError = true)] static extern int clonefile(string src, string dst, uint flags);

    // Issue #244: LibHac names the failed NCA header, but the player supplied a container holding several NCAs.
    sealed class NcaOpenException : Exception {
        public NcaOpenException(string input, string entry, InvalidDataException cause)
            : base($"cannot open NCA entry '{entry}' in '{input}': {cause.Message}", cause) { }
    }

    // A generic prod.keys check cannot know which master key generation a particular NSP requires.
    // Probe LibHac's own section-access predicate before extracting any data, so newer games fail
    // with a useful correction instead of a fatal MissingKeyException and an unusable partial build.
    static readonly string[] Firmware = {
        "1.0.0", "3.0.0", "3.0.1", "4.0.0", "5.0.0", "6.0.0", "6.2.0", "7.0.0", "8.1.0", "9.0.0", "9.1.0",
        "12.1.0", "13.0.0", "14.0.0", "15.0.0", "16.0.0", "17.0.0", "18.0.0", "19.0.0", "20.0.0", "21.0.0"
    };
    static readonly string[] KeyAreas = { "application", "ocean", "system" };
    sealed class KeysMissing : Exception { public KeysMissing(string message) : base(message) { } }

    // The missing key, if any, from the actual LibHac keyset. Do not inspect, log, or copy key values.
    // Compare every existing section, not the NCA's header alone: a header may decrypt even when
    // its game-data section needs a newer master key.
    static (int Rev, string Key, string File)? MissingKey(KeySet keys, List<Nca> ncas, string path) {
        (int Rev, string Key, string File)? newest = null;
        foreach (Nca n in ncas) {
            bool accessible = true;
            for (int i = 0; i < 4; i++) if (n.SectionExists(i) && !n.CanOpenSection(i)) accessible = false;
            if (accessible) continue;
            int revision = Math.Max(n.Header.KeyGeneration - 1, 0);
            if (n.Header.HasRightsId && !keys.ExternalKeySet.Contains(new RightsId(n.Header.RightsId))) {
                newest ??= (-1, "a title key (the NSP has no matching common ticket)", Path.GetFileName(path));
                continue;
            }
            int area = n.Header.KeyAreaKeyIndex;
            string key = n.Header.HasRightsId ? $"titlekek_{revision:x2}" :
                $"key_area_key_{(area < KeyAreas.Length ? KeyAreas[area] : area.ToString())}_{revision:x2}";
            if (newest == null || revision > newest.Value.Rev)
                newest = (revision, key, Path.GetFileName(path));
        }
        return newest;
    }

    static void RequireKeys(IEnumerable<(int Rev, string Key, string File)?> missing) {
        (int Rev, string Key, string File)? newest = null;
        int affected = 0;
        foreach (var m in missing) if (m != null) {
            affected++;
            if (newest == null || m.Value.Rev > newest.Value.Rev) newest = m;
        }
        if (newest == null) return;
        var (rev, key, file) = newest.Value;
        string others = affected > 1 ? $" (and {affected - 1} other package(s))" : "";
        if (rev < 0) throw new KeysMissing($"{file}{others}: {key}; use a complete dump containing the ticket for this content.");
        string firmware = rev < Firmware.Length ? $"{Firmware[rev]} or newer" : $"newer than {Firmware[^1]}";
        throw new KeysMissing($"{file}{others}: prod.keys cannot open an NCA section (missing {key}, master key revision {rev:x2}). " +
            $"Import fresh prod.keys dumped from your own Switch running firmware {firmware}, then retry the build.");
    }

    static int Main(string[] a) => Run(() => Extract(a));

    // File-data failures have their own handling below. A failure opening or traversing the filesystem cannot be recovered there.
    static int Run(Func<int> extract) {
        try { return extract(); }
        catch (PackageDamaged e) {
            Console.Error.WriteLine($"[RED] {e.Message}");
            return 4;
        }
        catch (NcaOpenException e) {
            Console.Error.WriteLine($"[RED] {e.Message}");
            return 4;
        }
        catch (KeysMissing e) {
            Console.Error.WriteLine($"[RED] {e.Message}");
            return 6;
        }
        catch (MissingKeyException e) {
            // Defense in depth for an NCA that escapes the up-front section check.
            Console.Error.WriteLine($"[RED] prod.keys is missing a key required to decrypt this game: {e.Message}. " +
                "Import a complete newer prod.keys dump from your own Switch and retry.");
            return 6;
        }
        catch (HorizonResultException e) when (HashError(e)) {
            Console.Error.WriteLine($"[RED] extraction stopped by a filesystem integrity check: {e.Message}");
            return 3;
        }
    }

    static int Extract(string[] a) {
        if (a.Length == 3 && a[1] == "--patch-meta")
            return PatchMetadata(ExternalKeyReader.ReadKeyFile(a[0]), a[2]);
        if (a.Length == 3 && a[1] == "--aoc-meta")
            return AocMetadata(ExternalKeyReader.ReadKeyFile(a[0]), a[2]);
        if (a.Length == 3 && a[1] == "--merged-meta")
            return Merged(ExternalKeyReader.ReadKeyFile(a[0]), a[2], null, null, false, null, null);
        if (a.Length == 3 && a[1] == "--program-meta")
            return Merged(ExternalKeyReader.ReadKeyFile(a[0]), a[2], null, null, false, null, null, programInventory: true);
        if (a.Length == 4 && a[1] == "--program-meta")
            return SeparatePrograms(ExternalKeyReader.ReadKeyFile(a[0]), a[2], a[3], null, null, false, null, null, null);
        bool manifest = Array.IndexOf(a, "--manifest") >= 0; a = Array.FindAll(a, s => s != "--manifest");
        g_allow = Array.IndexOf(a, "--allow-damaged") >= 0; a = Array.FindAll(a, s => s != "--allow-damaged");
        g_allowMedia = Array.IndexOf(a, "--allow-damaged-media") >= 0; a = Array.FindAll(a, s => s != "--allow-damaged-media");
        string verifyRomfs = null;
        uint? mergedVersion = null;
        int versionIdx = Array.IndexOf(a, "--version");
        if (versionIdx >= 0) {
            if (a.Length < 2 || (a[1] != "--merged" && a[1] != "--program-extract") ||
                a.Count(x => x == "--version") != 1 || versionIdx + 1 >= a.Length || !uint.TryParse(a[versionIdx + 1], out uint version)) {
                Console.Error.WriteLine("[RED] --version requires a numeric content version with --merged or --program-extract"); return 2;
            }
            mergedVersion = version;
            var parsed = new List<string>(a); parsed.RemoveAt(versionIdx + 1); parsed.RemoveAt(versionIdx); a = parsed.ToArray();
        }
        ulong? selectedProgram = null;
        int programIdx = Array.IndexOf(a, "--program");
        if (programIdx >= 0) {
            if (a.Length < 2 || (a[1] != "--merged" && a[1] != "--program-extract") || !mergedVersion.HasValue ||
                a.Count(x => x == "--program") != 1 || programIdx + 1 >= a.Length ||
                a[programIdx + 1].Length != 16 ||
                !ulong.TryParse(a[programIdx + 1], System.Globalization.NumberStyles.AllowHexSpecifier,
                                System.Globalization.CultureInfo.InvariantCulture, out ulong programId)) {
                Console.Error.WriteLine("[RED] --program requires a 16-digit program title ID with --merged or --program-extract and explicit --version"); return 2;
            }
            selectedProgram = programId;
            var parsed = new List<string>(a); parsed.RemoveAt(programIdx + 1); parsed.RemoveAt(programIdx); a = parsed.ToArray();
        }
        int verifyIdx = Array.IndexOf(a, "--verify-romfs");
        if (verifyIdx >= 0) {
            if (verifyIdx + 1 >= a.Length || a[verifyIdx + 1].StartsWith("--") || manifest) {
                Console.Error.WriteLine("usage: --verify-romfs <existing RomFS directory> (not with --manifest)");
                return 2;
            }
            verifyRomfs = a[verifyIdx + 1];
            var parsed = new List<string>(a);
            parsed.RemoveAt(verifyIdx + 1);
            parsed.RemoveAt(verifyIdx);
            a = parsed.ToArray();
        }
        if (a.Length < 4) { Console.Error.WriteLine("usage: nx_extract <prod.keys> <base.nsp> <update.nsp|-> <out dir> [base RomFS dir] [--manifest] [--allow-damaged] [--allow-damaged-media]\n       nx_extract <prod.keys> --aoc <dlc.nsp> <out dir>\n       nx_extract <prod.keys> --sysdata <firmware dir> <title id> <out dir>"); return 2; }
        if (a[1] == "--program-extract" && (!selectedProgram.HasValue || !mergedVersion.HasValue || a.Length < 5 || a.Length > 6)) {
            Console.Error.WriteLine("[RED] usage: --program-extract <base> <update|-> <out> [base RomFS dir] --version <N> --program <ID>"); return 2;
        }
        KeySet ks = ExternalKeyReader.ReadKeyFile(a[0]);
        if (a[1] == "--program-extract")
            return SeparatePrograms(ks, a[2], a[3], a[4], a.Length > 5 ? a[5] : null, manifest, verifyRomfs, mergedVersion, selectedProgram);
        if (a[1] == "--aoc") return Aoc(ks, a[2], a[3], a.Length > 4 ? a[4] : null);
        if (a[1] == "--sysdata") { if (a.Length < 5) { Console.Error.WriteLine("usage: nx_extract <prod.keys> --sysdata <firmware dir> <title id> <out dir>"); return 2; } return SysData(ks, a[2], Convert.ToUInt64(a[3], 16), a[4]); }
        if (a[1] == "--merged") return Merged(ks, a[2], a[3], a.Length > 4 ? a[4] : null, manifest, verifyRomfs, mergedVersion, selectedProgram: selectedProgram);
        var basePkg = OpenNsp(ks, a[1]); var updPkg = a[2] == "-" ? null : OpenNsp(ks, a[2]);
        RequireKeys(new[] { MissingKey(ks, basePkg, a[1]), updPkg == null ? null : MissingKey(ks, updPkg, a[2]) });
        // A package can hold the game's update as well (a cartridge dump rebuilt with the update merged in): the game is
        // the GameCard NCA, the update the Download one, whose RomFS is a patch (BKTR) over the game's. Reading the
        // patch as if it were the game gives a RomFS that cannot be read (its bucket tree's offsets do not fit).
        Nca baseProg = PickGame(basePkg) ?? throw new Exception("no Program NCA in the base NSP");
        Nca updProg = updPkg == null ? PickUpdate(basePkg, baseProg)
                                     : Pick(updPkg, NcaContentType.Program, baseProg.Header.TitleId) ?? throw new Exception("no Program NCA of the base game's program in the update NSP");
        // the control data of the update, when there is one: it holds the version that is packed
        Nca ctrl = updProg != null ? PickControl(updPkg ?? basePkg, baseProg.Header.TitleId, (byte)updProg.Header.DistributionType)
                                   : Pick(basePkg, NcaContentType.Control, baseProg.Header.TitleId);
        return ExtractTitles(baseProg, updProg, ctrl, a[3], a.Length > 4 ? a[4] : null, manifest, verifyRomfs);
    }

    // Ordinary and CNMT-selected extraction share identical integrity, recovery and verification behavior.
    static int ExtractTitles(Nca baseProg, Nca updProg, Nca ctrl, string outDir, string cmpDir, bool manifest, string verifyRomfs) {
        Console.WriteLine($"title {baseProg.Header.TitleId:x16}" + (updProg != null ? $", update {updProg.Header.TitleId:x16}" : ""));
        if (ctrl != null) {   // control data (NACP): display version and game name; a raw copy goes to <output dir>/control.nacp for naming the app
            byte[] nacp = Nacp(ctrl);
            Console.WriteLine($"display version {System.Text.Encoding.ASCII.GetString(nacp, 0x3060, 0x10).TrimEnd('\0')}");
            Console.WriteLine($"name {TitleName(nacp)}");
            Directory.CreateDirectory(outDir); File.WriteAllBytes(Path.Combine(outDir, "control.nacp"), nacp);
            var (icon, lang) = Icon(ctrl);   // the game icon for the app icon, saved as <output dir>/icon.jpg (build_ipa.sh picks it up)
            if (icon != null) { File.WriteAllBytes(Path.Combine(outDir, "icon.jpg"), icon); Console.WriteLine($"icon {lang} ({icon.Length} bytes)"); }
            else Console.WriteLine("no icon in the control data");
        }
        // Code section: the update's ExeFS is complete; opening it layered over the base gives the same result
        IFileSystem exefs = updProg != null ? baseProg.OpenFileSystemWithPatch(updProg, NcaSectionType.Code, IntegrityCheckLevel.ErrorOnInvalid) : baseProg.OpenFileSystem(NcaSectionType.Code, IntegrityCheckLevel.ErrorOnInvalid);
        Copy(exefs, Path.Combine(outDir, "ExeFS"), null);
        if (g_damaged.Count != 0) return Damaged(); // executable integrity is always strict
        string[] mods = Directory.GetFiles(Path.Combine(outDir, "ExeFS")); Array.Sort(mods, StringComparer.Ordinal);
        foreach (string p in mods) {   // build ID of every NSO module (main, sdk, subsdk*, rtld...)
            if (new FileInfo(p).Length < 0x50) continue;
            byte[] h = new byte[0x50]; using (var f = File.OpenRead(p)) f.ReadExactly(h);
            if (h[0] == 'N' && h[1] == 'S' && h[2] == 'O' && h[3] == '0') Console.WriteLine($"{Path.GetFileName(p)} build id {Convert.ToHexString(h, 0x40, 16).ToLowerInvariant()}");
        }
        // A program can embed all assets in its code modules (ANIMAL WELL 1.0.10).
        // Preserve the extraction layout without asking LibHac to open an absent section.
        if (!baseProg.SectionExists(1) && (updProg == null || !updProg.SectionExists(1))) {
            if (verifyRomfs != null && Directory.EnumerateFiles(verifyRomfs, "*", System.IO.SearchOption.AllDirectories).GetEnumerator().MoveNext())
                throw new InvalidDataException("cached RomFS is not empty, but the game has no data section");
            if (verifyRomfs == null) Directory.CreateDirectory(Path.Combine(outDir, "RomFS"));
            if (manifest) File.WriteAllText(Path.Combine(outDir, "romfs_manifest.tsv"), "# path\tbytes\tfirst 32 bytes (hex)\n");
            Console.WriteLine("program has no data section: empty RomFS");
            return Damaged();
        }
        IStorage romfs = updProg != null ? baseProg.OpenStorageWithPatch(updProg, NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid) : baseProg.OpenStorage(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
        g_retry = resources => {
            var freshBase = ReopenNca(baseProg, resources);
            var freshUpdate = updProg == null ? null : ReferenceEquals(baseProg, updProg)
                ? freshBase : ReopenNca(updProg, resources);
            return new RomFsFileSystem(freshUpdate != null
                ? freshBase.OpenStorageWithPatch(freshUpdate, NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid)
                : freshBase.OpenStorage(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid));
        };
        // the same RomFS without hash checks, used only on explicit recovery requests
        g_lenient = () => new RomFsFileSystem(updProg != null ? baseProg.OpenStorageWithPatch(updProg, NcaSectionType.Data, IntegrityCheckLevel.IgnoreOnInvalid) : baseProg.OpenStorage(NcaSectionType.Data, IntegrityCheckLevel.IgnoreOnInvalid));
        if (verifyRomfs != null) VerifyRomFS(new RomFsFileSystem(romfs), verifyRomfs);
        else if (manifest) Manifest(new RomFsFileSystem(romfs), Path.Combine(outDir, "romfs_manifest.tsv"));
        else Copy(new RomFsFileSystem(romfs), Path.Combine(outDir, "RomFS"), cmpDir);
        int status = Damaged();
        if (status == 0 && g_mediaWarnings.Count != 0) File.WriteAllLines(Path.Combine(outDir, "romfs_integrity_warnings.txt"), g_mediaWarnings);
        return status;
    }

    // Files whose data failed the hash check: listed at the end; exit code 3 unless --allow-damaged
    static readonly List<string> g_damaged = new List<string>();
    static readonly List<string> g_mediaWarnings = new List<string>();
    static bool g_allow, g_allowMedia, g_unrecovered;
    static Func<IFileSystem> g_lenient; static IFileSystem g_lenientFs;
    static Func<List<IDisposable>, IFileSystem> g_retry;
    // Remember the exact package entry selected by the normal or CNMT path.
    static readonly Dictionary<Nca, (KeySet Keys, string Path, string Entry)> g_ncaSources = new();
    static bool IsRecoverableMedia(string path) {
        string ext = Path.GetExtension(path);
        return (path.StartsWith("/Movie/", StringComparison.OrdinalIgnoreCase) && ext.Equals(".webm", StringComparison.OrdinalIgnoreCase)) ||
               (path.StartsWith("/Sound/", StringComparison.OrdinalIgnoreCase) && ext.Equals(".bfstm", StringComparison.OrdinalIgnoreCase));
    }
    static bool HashError(HorizonResultException e) => e.ResultValue.Module == 2 && e.ResultValue.Description >= 4600 && e.ResultValue.Description < 4700;   // fs: integrity verification failures (2002-46xx)
    static int Damaged() {
        if (g_damaged.Count == 0) return 0;
        foreach (string p in g_damaged) Console.WriteLine($"[{(g_mediaWarnings.Contains(p) ? "WARN" : "RED")}] hash check failed: {p}");
        if (!g_unrecovered && (g_allow || g_allowMedia)) {
            Console.WriteLine($"[WARN] {g_damaged.Count} files written as read; integrity NOT verified ({(g_allow ? "--allow-damaged" : "--allow-damaged-media")})"); return 0;
        }
        Console.WriteLine($"[RED] the NSP is damaged: " +
                          $"{g_damaged.Count} files fail the NCA hash check; source corruption or a verification/read error is possible. " +
                          "Verify the source independently; for unverified movie/music data only, explicitly enable media recovery.");
        return 3;
    }

    // DLC NSP: one data NCA (content type PublicData / Data) + a meta NCA + the ticket; only the data NCA's RomFS is written
    static int Aoc(KeySet ks, string nsp, string outDir, string tidArg = null) {
        var pkg = OpenNsp(ks, nsp);
        ulong? tid = null;
        if (tidArg != null) {
            try { tid = Convert.ToUInt64(tidArg, 16); }
            catch (Exception) { Console.Error.WriteLine($"[RED] the DLC's title ID must be a hex number: {tidArg}"); return 2; }
        }
        // A merged or DLC-only bundle can hold several data NCAs. Select the requested
        // title ID before testing keys or reading its RomFS; never mount another DLC's data.
        Nca data = Pick(pkg, NcaContentType.PublicData, tid) ?? Pick(pkg, NcaContentType.Data, tid);
        if (data == null) {
            Console.Error.WriteLine($"[RED] no data NCA of DLC {(tidArg ?? "(unspecified)")} in {Path.GetFileName(nsp)}");
            return 4;
        }
        RequireKeys(new[] { MissingKey(ks, new List<Nca> { data }, nsp) });
        Console.WriteLine($"add-on content {data.Header.TitleId:x16}");
        Directory.CreateDirectory(outDir);
        Copy(new RomFsFileSystem(data.OpenStorage(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid)), outDir, null);
        return Damaged();
    }

    // System data from a firmware dump: every .nca in the folder (a file, or a folder of 00, 01... parts as the NAND keeps large ones), the data NCA whose title ID matches
    static int SysData(KeySet ks, string dir, ulong id, string outDir) {
        Nca data = null; int n = 0;
        foreach (string path in Directory.EnumerateFileSystemEntries(dir)) {
            IStorage st;
            if (File.Exists(path)) st = new LocalStorage(path, FileAccess.Read);
            else if (File.Exists(Path.Combine(path, "00"))) { var parts = new List<IStorage>(); for (int i = 0; File.Exists(Path.Combine(path, $"{i:d2}")); i++) parts.Add(new LocalStorage(Path.Combine(path, $"{i:d2}"), FileAccess.Read)); st = new ConcatenationStorage(parts, true); }
            else continue;
            Nca nca; try { nca = new Nca(ks, st); n++; } catch (Exception) { continue; }   // not an NCA (or not one these keys open)
            if (nca.Header.TitleId == id && (nca.Header.ContentType == NcaContentType.PublicData || nca.Header.ContentType == NcaContentType.Data)) { data = nca; break; }
        }
        if (data == null) { Console.Error.WriteLine($"[RED] no data NCA of {id:x16} among the {n} NCAs in {dir}"); return 4; }
        Console.WriteLine($"system data {id:x16} ({n} NCAs read)");
        Directory.CreateDirectory(outDir);
        Copy(new RomFsFileSystem(data.OpenStorage(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid)), outDir, null);
        return Damaged();
    }

    // Read the content meta, not the dump filename or a display version from NACP.
    // Standard NSZ/XCZ dumps leave the small meta NCA uncompressed.
    // PackagedContentMetaHeader is 0x20 bytes. The patch extended header
    // starts immediately after it; offset 0x10 is the content/meta counts,
    // not the application ID. Validate the declared layout before using it.
    static (ulong Title, uint Version, ulong Application) ReadPatchIdentity(byte[] prefix, long size, ulong ncaTitle) {
        if (prefix.Length < 0x38 || size < 0x38 || prefix[0xC] != 0x81)
            throw new PackageDamaged("invalid or truncated Patch CNMT header");
        int extended = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0xE));
        int contentCount = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0x10));
        int metaCount = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0x12));
        uint extendedData = BinaryPrimitives.ReadUInt32LittleEndian(prefix.AsSpan(0x2C));
        long minimum = 0x20L + extended + 0x38L * contentCount + 0x10L * metaCount + extendedData + 0x20;
        if (extended < 0x18 || minimum > size)
            throw new PackageDamaged("Patch CNMT declared tables or extended data exceed its size");
        ulong title = BinaryPrimitives.ReadUInt64LittleEndian(prefix);
        ulong application = BinaryPrimitives.ReadUInt64LittleEndian(prefix.AsSpan(0x20));
        uint version = BinaryPrimitives.ReadUInt32LittleEndian(prefix.AsSpan(8));
        if (title != ncaTitle)
            throw new PackageDamaged("Patch content meta title does not match its NCA");
        if (application == 0 || (application & 0xfffUL) != 0 || title != (application | 0x800UL))
            throw new PackageDamaged("Patch CNMT application ID does not match its patch title");
        return (title, version, application);
    }

    static int PatchMetadata(KeySet keys, string path) {
        const byte Application = 0x80, Patch = 0x81;
        bool hasBase = false;
        var records = new List<(ulong Title, uint Version, ulong Application)>();
        foreach (Nca nca in OpenNsp(keys, path)) {
            if (nca.Header.ContentType != NcaContentType.Meta) continue;
            IFileSystem fs = nca.OpenFileSystem(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
            foreach (DirectoryEntryEx entry in fs.EnumerateEntries("*", SearchOptions.Default)) {
                if (!entry.Name.EndsWith(".cnmt", StringComparison.OrdinalIgnoreCase)) continue;
                using var file = new UniqueRef<IFile>();
                fs.OpenFile(ref file.Ref, entry.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
                file.Get.GetSize(out long size).ThrowIfFailure();
                if (size < 0x20) throw new PackageDamaged("truncated CNMT common header");
                byte[] prefix = new byte[(int)Math.Min(size, 0x38L)];
                file.Get.Read(out long read, 0, prefix, ReadOption.None).ThrowIfFailure();
                if (read != prefix.Length) throw new PackageDamaged("incomplete CNMT header read");
                hasBase |= prefix[0xC] == Application;
                if (prefix[0xC] == Patch)
                    records.Add(ReadPatchIdentity(prefix, size, nca.Header.TitleId));
            }
        }
        if (hasBase || records.Count != 1) {
            Console.Error.WriteLine("[RED] Select a separate dump containing exactly one readable game update.");
            return 2;
        }
        var item = records[0];
        Console.WriteLine($"patch {item.Title:X16} {item.Version} {item.Application:X16}");
        return 0;
    }

    // A standalone add-on dump may contain multiple AOC records. Read the
    // authenticated extended header (application ID, required application
    // version), rather than guessing from a filename or granting entitlement.
    static int AocMetadata(KeySet keys, string path) {
        var records = new Dictionary<ulong, (uint Version, ulong Application, uint Required)>();
        foreach (Nca nca in OpenNsp(keys, path)) {
            if (nca.Header.ContentType != NcaContentType.Meta) continue;
            IFileSystem fs = nca.OpenFileSystem(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
            foreach (DirectoryEntryEx entry in fs.EnumerateEntries("*", SearchOptions.Default)) {
                if (!entry.Name.EndsWith(".cnmt", StringComparison.OrdinalIgnoreCase)) continue;
                using var file = new UniqueRef<IFile>();
                fs.OpenFile(ref file.Ref, entry.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
                file.Get.GetSize(out long size).ThrowIfFailure();
                if (size < 0x30) throw new PackageDamaged("truncated AddOnContent CNMT header");
                byte[] prefix = new byte[0x30];
                file.Get.Read(out long read, 0, prefix, ReadOption.None).ThrowIfFailure();
                if (read != prefix.Length || prefix[0xC] != 0x82)
                    throw new PackageDamaged("Select separate DLC dumps, not a base game or game update.");
                int extended = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0xE));
                int contentCount = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0x10));
                int metaCount = BinaryPrimitives.ReadUInt16LittleEndian(prefix.AsSpan(0x12));
                long minimum = 0x20L + extended + 0x38L * contentCount + 0x10L * metaCount + 0x20;
                if (extended < 0x10 || minimum > size)
                    throw new PackageDamaged("AddOnContent CNMT declared tables exceed its size");
                ulong title = BinaryPrimitives.ReadUInt64LittleEndian(prefix);
                uint version = BinaryPrimitives.ReadUInt32LittleEndian(prefix.AsSpan(8));
                ulong application = BinaryPrimitives.ReadUInt64LittleEndian(prefix.AsSpan(0x20));
                uint required = BinaryPrimitives.ReadUInt32LittleEndian(prefix.AsSpan(0x28));
                if (title != nca.Header.TitleId || application == 0 || (application & 0xfffUL) != 0 ||
                    title <= application || title - application <= 0x1000UL || title - application >= 0x2000UL ||
                    records.ContainsKey(title))
                    throw new PackageDamaged("invalid or duplicate AddOnContent identity");
                records.Add(title, (version, application, required));
            }
        }
        if (records.Count == 0) throw new PackageDamaged("no readable AddOnContent CNMT");
        foreach (var item in records)
            Console.WriteLine($"aoc {item.Key:X16} {item.Value.Version} {item.Value.Application:X16} {item.Value.Required}");
        return 0;
    }

    sealed class PackageDamaged : Exception { public PackageDamaged(string m) : base(m) { } }
    internal static IStorage PackageStorage(IStorage source) {
        source.GetSize(out long size).ThrowIfFailure();
        if (size < 16) throw new InvalidDataException("truncated PFS0 header");
        byte[] first = new byte[16]; source.Read(0, first).ThrowIfFailure();
        if (!first.AsSpan(0, 4).SequenceEqual("PFS0"u8)) return source;
        uint count = BinaryPrimitives.ReadUInt32LittleEndian(first.AsSpan(4));
        uint strings = BinaryPrimitives.ReadUInt32LittleEndian(first.AsSpan(8));
        long headerSize = 16 + 24L * count + strings;
        if (headerSize > size || headerSize > (64L << 20)) throw new InvalidDataException("invalid PFS0 file-name table size");
        byte[] header = new byte[(int)headerSize + 1];
        source.Read(0, header.AsSpan(0, (int)headerSize)).ThrowIfFailure();
        for (int i = 0; i < count; i++) {
            ulong fileOffset = BinaryPrimitives.ReadUInt64LittleEndian(header.AsSpan(16 + 24 * i));
            ulong fileSize = BinaryPrimitives.ReadUInt64LittleEndian(header.AsSpan(16 + 24 * i + 8));
            ulong available = (ulong)(size - headerSize);
            // Check against the original payload before the optional virtual NUL is inserted.
            // Subtraction avoids wrapping a damaged 64-bit offset/size into an apparently valid range.
            if (fileOffset > available || fileSize > available - fileOffset)
                throw new InvalidDataException($"PFS0 entry {i} lies outside the package payload (offset {fileOffset}, size {fileSize}, available {available})");
            uint offset = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(16 + 24 * i + 16));
            if (offset >= strings) throw new InvalidDataException("PFS0 file-name offset outside the string table");
        }
        if (strings == 0 || header[(int)headerSize - 1] == 0) return source;
        // Older NSZ writers omitted the last NUL. Insert it in a virtual header, leaving the source and NCA bytes untouched.
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8), strings + 1);
        Console.WriteLine("PFS0: reading a missing final file-name terminator through an in-memory header");
        return new LibHac.Tools.FsSystem.ConcatenationStorage(new IStorage[] {
            new MemoryStorage(header), new SubStorage(source, headerSize, size - headerSize)
        }, false);
    }

    // Open an NSP (PFS0) or the secure partition of an XCI, import the common tickets, list all NCAs
    static List<Nca> OpenNsp(KeySet ks, string path) => OpenNamedNsp(ks, path, null);
    static IFileSystem OpenPackage(KeySet ks, string path, LocalStorage st0) {
        IFileSystem pfs;
        st0.GetSize(out long size).ThrowIfFailure(); long card = -1;
        if (size < 4) throw new PackageDamaged($"{Path.GetFileName(path)}: truncated package header");
        byte[] magic = new byte[4]; st0.Read(0, magic).ThrowIfFailure();
        bool pfs0 = System.Text.Encoding.ASCII.GetString(magic) == "PFS0";
        if (!pfs0) {   // an NSP's payload may contain HEAD too
            foreach (long at in new long[] { 0, 0x1000 }) {   // as identification's dump_files: a card dump may retain its key area
                if (size < at + 0x104) continue;
                st0.Read(at + 0x100, magic).ThrowIfFailure();
                if (System.Text.Encoding.ASCII.GetString(magic) == "HEAD") { card = at; break; }
            }
        }
        if (card >= 0) {
            // The returned NCAs still read this storage: keep the borrowed view and its base alive, as for an ordinary card.
            var xci = new Xci(ks, card == 0 ? st0 : new SubStorage(st0, card, size - card));
            if (!xci.HasPartition(XciPartitionType.Secure)) throw new Exception($"no secure partition in {path}");
            pfs = xci.OpenPartition(XciPartitionType.Secure);
        } else {
            IStorage storage = st0;
            if (pfs0) {
                try { storage = PackageStorage(st0); }
                catch (InvalidDataException e) { throw new PackageDamaged($"{Path.GetFileName(path)}: {e.Message}; check that the package is complete"); }
            }
            var p = new PartitionFileSystem(); p.Initialize(storage).ThrowIfFailure(); pfs = p;
        }
        return pfs;
    }

    // A fresh filesystem over an old NCA still borrows the original package handle.
    // Reopen the selected entry itself, without reselecting programs or importing tickets.
    static Nca ReopenNca(Nca original, List<IDisposable> resources) {
        if (!g_ncaSources.TryGetValue(original, out var source))
            throw new InvalidDataException("verified retry has no source package for selected NCA");
        var storage = new LocalStorage(source.Path, FileAccess.Read);
        resources.Add(storage);
        var package = OpenPackage(source.Keys, source.Path, storage);
        resources.Add(package);
        using var file = new UniqueRef<IFile>();
        package.OpenFile(ref file.Ref, source.Entry.ToU8Span(), OpenMode.Read).ThrowIfFailure();
        var entry = file.Release().AsStorage();
        resources.Add(entry);
        return new Nca(source.Keys, entry);
    }

    static List<Nca> OpenNamedNsp(KeySet ks, string path, Dictionary<Nca, string> names, bool headerOnlyNcz = false) {
        var st0 = new LocalStorage(path, FileAccess.Read);
        var pfs = OpenPackage(ks, path, st0);
        var ncas = new List<Nca>();
        foreach (DirectoryEntryEx e in pfs.EnumerateEntries("*", SearchOptions.Default)) {
            using var f = new UniqueRef<IFile>();
            pfs.OpenFile(ref f.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
            IStorage st = f.Release().AsStorage();
            if (e.Name.EndsWith(".tik", StringComparison.OrdinalIgnoreCase)) {
                byte[] t = new byte[0x2c0]; st.Read(0, t).ThrowIfFailure();
                if (t[0x281] != 0) { Console.Error.WriteLine($"[RED] {e.Name} is not a common ticket; supply the title key separately"); continue; }
                ks.ExternalKeySet.Add(new RightsId(t.AsSpan(0x2a0, 0x10)), new AccessKey(t.AsSpan(0x180, 0x10))).ThrowIfFailure();
            } else if (e.Name.EndsWith(".nca", StringComparison.OrdinalIgnoreCase)) {
                Nca nca;
                try { nca = new Nca(ks, st); }
                catch (InvalidDataException x) { throw new NcaOpenException(path, e.Name, x); }
                catch (HorizonResultException x) when (x.ResultValue.Module == 2 && x.ResultValue.Description == 3005) {
                    throw new PackageDamaged($"cannot open NCA entry '{e.Name}' in '{path}': header read outside entry bounds ({x.Message}); check that this package is complete");
                }
                ncas.Add(nca);
                g_ncaSources.Add(nca, (ks, path, e.FullPath));
                if (names != null) names.Add(nca, e.Name);
            } else if (headerOnlyNcz && e.Name.EndsWith(".ncz", StringComparison.OrdinalIgnoreCase)) {
                // NCZ keeps the original 0x4000-byte NCA header region.
                // Only inventory may consume this view, never extraction.
                st.GetSize(out long compressedSize).ThrowIfFailure();
                if (compressedSize < 0x4000)
                    throw new PackageDamaged($"{Path.GetFileName(path)}: truncated NCZ header in {e.Name}");
                Nca nca;
                try { nca = new Nca(ks, st.Slice(0, 0x4000)); }
                catch (InvalidDataException x) { throw new NcaOpenException(path, e.Name, x); }
                if (nca.Header.ContentType == NcaContentType.Meta)
                    throw new PackageDamaged($"{Path.GetFileName(path)}: compressed metadata {e.Name}; inventory requires an uncompressed CNMT NCA");
                ncas.Add(nca);
                if (names != null) names.Add(nca, e.Name);
            }
        }
        return ncas;
    }
    // A multi-program application has a Program and a Control NCA per program index (ROMANCE OF THE THREE KINGDOMS 8 REMAKE: its update 1.1.3 adds a whole second program,
    // title ID …0001, beside the game's patch, …0000): with no title ID the lowest one (program index 0, the game), else the NCA of that title ID
    static Nca Pick(List<Nca> l, NcaContentType t, ulong? id = null) {
        Nca r = null;
        foreach (Nca n in l) if (n.Header.ContentType == t && (id == null ? r == null || n.Header.TitleId < r.Header.TitleId : n.Header.TitleId == id)) r = n;
        return r;
    }

    // The game itself, not its update: a cartridge dump rebuilt with the update merged in holds the game's card NCA
    // (card distribution) beside the update's download NCA, and both carry the game's title ID, so the title ID alone
    // does not tell them apart. The card NCA is the game's; the download one is a patch (BKTR) over it.
    // Upstream: distinguish the actual patch section from the base program.
    static bool IsPatch(Nca n) {
        for (int i = 0; i < 4; i++) if (n.Header.IsSectionEnabled(i) && n.Header.GetFsHeader(i).IsPatchSection()) return true;
        return false;
    }
    static Nca PickGame(List<Nca> l) {
        Nca r = null;
        foreach (Nca n in l) if (n.Header.ContentType == NcaContentType.Program && !IsPatch(n) &&
            (r == null || (n.Header.DistributionType == DistributionType.GameCard && r.Header.DistributionType != DistributionType.GameCard) ||
             (n.Header.DistributionType == r.Header.DistributionType && n.Header.TitleId < r.Header.TitleId))) r = n;
        return r;   // an NSP: its program NCA is the game (downloaded, but not a patch)
    }

    // The update inside the same package, when there is one (a cartridge dump rebuilt with the update merged in): its
    // download NCA of that title. A package whose only program NCA is the game's own (an NSP) has no update in it.
    static Nca PickUpdate(List<Nca> l, Nca game) {
        Nca r = null;
        foreach (Nca n in l) if (n != game && n.Header.ContentType == NcaContentType.Program && n.Header.DistributionType == DistributionType.Download && n.Header.TitleId == game.Header.TitleId) r = n;
        return r;
    }

    // The control data with that title ID and that distribution (the update's control holds its version: the game's
    // own control holds the version of the card). A dump whose controls all carry one distribution has none of that
    // distribution: then any control of that title is taken.
    static Nca PickControl(List<Nca> l, ulong id, byte distr) {
        Nca r = null;
        foreach (Nca n in l) if (n.Header.ContentType == NcaContentType.Control && n.Header.TitleId == id && (byte)n.Header.DistributionType == distr) r = n;
        if (r != null) return r;
        foreach (Nca n in l) if (n.Header.ContentType == NcaContentType.Control && n.Header.TitleId == id) r = n;
        return r;
    }

    // Resolve the CNMT's content IDs, not distribution flags or archive order.
    // A missing program-0 entry must never fall back to a patch or a different program.
    static Nca ContentOf(Cnmt meta, LibHac.Ncm.ContentType kind, Dictionary<Nca, string> names, ulong programId) {
        if (meta == null) return null;
        var expected = kind == LibHac.Ncm.ContentType.Program ? NcaContentType.Program : NcaContentType.Control;
        var ids = new HashSet<string>(meta.ContentEntries.Where(c => c.Type == kind).Select(c => Convert.ToHexString(c.NcaId)), StringComparer.OrdinalIgnoreCase);
        var found = names.Where(e => e.Key.Header.ContentType == expected && e.Key.Header.TitleId == programId &&
            ids.Contains(Path.GetFileNameWithoutExtension(e.Value))).Select(e => e.Key).ToArray();
        return found.Length == 1 ? found[0] : null;
    }

    // A program inventory is metadata/header discovery only, never an
    // authorization to launch or a claim that a BKTR patch is self-contained.
    // Use the CNMT IdOffset byte rather than inferring an index from filenames.
    sealed class ProgramSet {
        public readonly Dictionary<int, Nca> Programs = new();
        public readonly Dictionary<int, Nca> Controls = new();
    }

    static ProgramSet ProgramEntries(byte[] bytes, ulong application, Dictionary<Nca, string> names, bool isBase) {
        int extended = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(0xE));
        int count = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(0x10));
        int metaCount = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(0x12));
        if (extended < (isBase ? 0x10 : 0x18) ||
            0x20L + extended + 0x38L * count + 0x10L * metaCount + 0x20 > bytes.Length)
            throw new PackageDamaged("program CNMT declared tables exceed its size");
        var entries = new ProgramSet();
        var slots = new HashSet<(byte Kind, int Index)>();
        var contentIds = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < count; i++) {
            int at = 0x20 + extended + 0x38 * i;
            byte kind = bytes[at + 0x36];
            int index = bytes[at + 0x37];
            if (kind != (byte)LibHac.Ncm.ContentType.Program && kind != (byte)LibHac.Ncm.ContentType.Control)
                continue;
            var expected = kind == (byte)LibHac.Ncm.ContentType.Program ? NcaContentType.Program : NcaContentType.Control;
            string id = Convert.ToHexString(bytes.AsSpan(at + 0x20, 0x10));
            if (!slots.Add((kind, index)) || !contentIds.Add(id))
                throw new PackageDamaged("duplicate CNMT program/control slot or content ID");
            var found = names.Where(e => string.Equals(Path.GetFileNameWithoutExtension(e.Value), id, StringComparison.OrdinalIgnoreCase))
                             .Select(e => e.Key).ToArray();
            if (found.Length != 1 || found[0].Header.ContentType != expected ||
                found[0].Header.TitleId != application + (ulong)index)
                throw new PackageDamaged($"CNMT program/control content {id} does not resolve uniquely to program index {index}");
            if (expected == NcaContentType.Program) {
                if (isBase && IsPatch(found[0]))
                    throw new PackageDamaged("base program inventory refers to a patch NCA");
                entries.Programs.Add(index, found[0]);
            } else entries.Controls.Add(index, found[0]);
        }
        return entries;
    }

    static (ulong Application, ProgramSet Base, SortedDictionary<uint, ProgramSet> Updates) ReadProgramInventory(
        List<(ulong Title, byte[] Bytes)> records, Dictionary<Nca, string> names,
        List<(ulong Title, byte[] Bytes)> externalRecords = null, Dictionary<Nca, string> externalNames = null) {
        bool separate = externalRecords != null;
        foreach (var r in separate ? records.Concat(externalRecords) : records) {
            if (r.Bytes.Length < 0x20 || BinaryPrimitives.ReadUInt64LittleEndian(r.Bytes) != r.Title)
                throw new PackageDamaged("CNMT common header is truncated or does not match its NCA");
        }
        var apps = records.Where(r => r.Bytes[0xC] == 0x80).ToArray();
        if (apps.Length != 1)
            throw new PackageDamaged("program inventory requires exactly one application CNMT");
        ulong app = apps[0].Title;
        if (app == 0 || (app & 0xfffUL) != 0)
            throw new PackageDamaged("invalid program inventory application ID");
        var basePrograms = ProgramEntries(apps[0].Bytes, app, names, isBase: true);
        if (!basePrograms.Programs.ContainsKey(0))
            throw new PackageDamaged("program inventory is missing the base launcher");
        var updates = new SortedDictionary<uint, ProgramSet>();
        if (separate && (records.Any(r => r.Bytes[0xC] == 0x81) ||
            externalRecords.Any(r => r.Bytes[0xC] == 0x80) ||
            externalRecords.Count(r => r.Bytes[0xC] == 0x81) != 1))
            throw new PackageDamaged("separate program sources require a base without embedded patches and exactly one external patch CNMT");
        var patchRecords = separate ? externalRecords : records;
        var patchNames = separate ? externalNames : names;
        foreach (var r in patchRecords.Where(r => r.Bytes[0xC] == 0x81)) {
            var identity = ReadPatchIdentity(r.Bytes, r.Bytes.Length, r.Title);
            if (identity.Application != app || identity.Version == 0 || updates.ContainsKey(identity.Version))
                throw new PackageDamaged("unrelated or duplicate program inventory patch version");
            updates.Add(identity.Version, ProgramEntries(r.Bytes, app, patchNames, isBase: false));
        }
        return (app, basePrograms, updates);
    }

    static int PrintProgramInventory(List<(ulong Title, byte[] Bytes)> records, Dictionary<Nca, string> names) {
        return WriteProgramInventory(ReadProgramInventory(records, names));
    }

    static int PrintSeparateProgramInventory(List<(ulong Title, byte[] Bytes)> records, Dictionary<Nca, string> names,
        List<(ulong Title, byte[] Bytes)> externalRecords, Dictionary<Nca, string> externalNames) {
        return WriteProgramInventory(ReadProgramInventory(records, names, externalRecords, externalNames));
    }

    static int WriteProgramInventory((ulong Application, ProgramSet Base, SortedDictionary<uint, ProgramSet> Updates) inventory) {
        ulong app = inventory.Application;
        var basePrograms = inventory.Base.Programs;
        var updates = inventory.Updates;
        // Publish only after all snapshots are validated, so a malformed
        // later patch cannot leave behind a seemingly usable partial inventory.
        foreach (int index in basePrograms.Keys.OrderBy(i => i))
            Console.WriteLine($"program {app:X16} 0 {app + (ulong)index:X16} base");
        foreach (var patch in updates) {
            foreach (int index in basePrograms.Keys.Union(patch.Value.Programs.Keys).OrderBy(i => i)) {
                bool hasBase = basePrograms.TryGetValue(index, out Nca baseNca);
                bool hasUpdate = patch.Value.Programs.TryGetValue(index, out Nca updateNca);
                string source = !hasBase ? "update-only" :
                    !hasUpdate || ReferenceEquals(baseNca, updateNca) ? "base-only" : "patched";
                Console.WriteLine($"program {app:X16} {patch.Key} {app + (ulong)index:X16} {source}");
            }
        }
        return 0;
    }

    // Exact selection shares the same CNMT resolution as inventory. A null
    // base is an update-only candidate, never a claim of section independence.
    // Actual extraction must prove the selected update's self-containment.
    static (Nca Base, Nca Update, Nca Control) SelectProgram(
        List<(ulong Title, byte[] Bytes)> records, Dictionary<Nca, string> names, ulong program, uint version) {
        return SelectInventoryProgram(ReadProgramInventory(records, names), program, version);
    }

    static (Nca Base, Nca Update, Nca Control) SelectSeparateProgram(
        List<(ulong Title, byte[] Bytes)> records, Dictionary<Nca, string> names,
        List<(ulong Title, byte[] Bytes)> externalRecords, Dictionary<Nca, string> externalNames,
        ulong program, uint version) {
        return SelectInventoryProgram(ReadProgramInventory(records, names, externalRecords, externalNames), program, version);
    }

    static (Nca Base, Nca Update, Nca Control) SelectInventoryProgram(
        (ulong Application, ProgramSet Base, SortedDictionary<uint, ProgramSet> Updates) inventory, ulong program, uint version) {
        if (program < inventory.Application || program - inventory.Application > 255)
            throw new PackageDamaged("selected program does not belong to the application");
        int index = (int)(program - inventory.Application);
        ProgramSet update = null;
        if (version != 0 && !inventory.Updates.TryGetValue(version, out update))
            throw new PackageDamaged("selected program content version is not present");
        inventory.Base.Programs.TryGetValue(index, out Nca baseNca);
        Nca updateNca = null, control = null;
        if (update != null) {
            update.Programs.TryGetValue(index, out updateNca);
            update.Controls.TryGetValue(index, out control);
        }
        if (baseNca == null && updateNca == null)
            throw new PackageDamaged("selected program is not present at the requested version");
        if (ReferenceEquals(baseNca, updateNca)) updateNca = null;
        if (control == null) inventory.Base.Controls.TryGetValue(index, out control);
        return (baseNca, updateNca, control);
    }

    // Backport of seedds/nxnative SelfContainedSection (pinned 3ea0dd13),
    // with fail-closed bounds and progress checks. Opening a raw relocation
    // table is not permission to read its payload or publish any game files.
    static bool SelfContainedSection(Nca program, NcaSectionType section) {
        int index = Nca.GetSectionIndexFromType(section, program.Header.ContentType);
        if (!program.SectionExists(index)) return section != NcaSectionType.Code;
        var fs = program.GetFsHeader(index);
        if (fs.ExistsSparseLayer()) return false;
        if (!fs.IsPatchSection()) return true;
        using var raw = program.OpenRawStorageWithPatch(program, index);
        if (raw is not IndirectStorage patch) return false;
        patch.GetSize(out long size).ThrowIfFailure();
        if (size <= 0) return false;
        Span<IndirectStorage.Entry> entries = stackalloc IndirectStorage.Entry[256];
        for (long offset = 0; offset < size;) {
            patch.GetEntryList(entries, out int count, offset, size - offset).ThrowIfFailure();
            if (count <= 0 || count > entries.Length) return false;
            long previous = -1;
            foreach (var entry in entries[..count]) {
                long current = entry.GetVirtualOffset();
                if (entry.StorageIndex != 1 || current < 0 || current >= size || current <= previous)
                    return false;
                previous = current;
            }
            if (entries[0].GetVirtualOffset() > offset) return false;
            if (count < entries.Length) return true;
            // Revisit the final entry of a full batch; never skip a boundary.
            long next = entries[count - 1].GetVirtualOffset();
            if (next <= offset || next >= size) return false;
            offset = next;
        }
        return false;
    }

    static void VerifyStandaloneUpdate(Nca program) {
        if (program == null || program.Header.ContentType != NcaContentType.Program ||
            g_allow || g_allowMedia)
            throw new PackageDamaged("update-only program requires strict self-contained sections");
        for (int i = 0; i < 4; i++)
            if (program.SectionExists(i) && program.GetFsHeader(i).ExistsSparseLayer())
                throw new PackageDamaged("update-only program has a sparse section and needs a matching base");
        if (!SelfContainedSection(program, NcaSectionType.Code) ||
            !SelfContainedSection(program, NcaSectionType.Data))
            throw new PackageDamaged("update-only program requires verified self-contained sections (code required; no base relocations)");
    }

    static int ExtractSelectedProgram((Nca Base, Nca Update, Nca Control) selection,
        ulong program, uint version, string outDir, string cmpDir, bool manifest, string verifyRomfs) {
        if (selection.Base == null) {
            VerifyStandaloneUpdate(selection.Update);
            Console.WriteLine($"self-contained update program {program:X16}");
        }
        Console.WriteLine($"selected program {program:X16} content version v{version}");
        // LibHac applies the BKTR relocation map with Open*WithPatch. The
        // update is used as both arguments only after proving no base reads.
        // ExtractTitles still performs the normal strict filesystem checks.
        return ExtractTitles(selection.Base ?? selection.Update, selection.Update,
                             selection.Control, outDir, cmpDir, manifest, verifyRomfs);
    }

    static List<(ulong Title, byte[] Bytes)> ReadNamedMetadata(KeySet ks, string path, Dictionary<Nca, string> names, bool headerOnly) {
        var ncas = OpenNamedNsp(ks, path, names, headerOnlyNcz: headerOnly);
        var metaNcas = ncas.Where(n => n.Header.ContentType == NcaContentType.Meta).ToList();
        RequireKeys(new[] { MissingKey(ks, metaNcas, path) });
        var records = new List<(ulong Title, byte[] Bytes)>();
        foreach (var nca in metaNcas) {
            var fs = nca.OpenFileSystem(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
            foreach (DirectoryEntryEx de in fs.EnumerateEntries("*", SearchOptions.RecurseSubdirectories)) {
                if (!de.FullPath.EndsWith(".cnmt", StringComparison.OrdinalIgnoreCase)) continue;
                using var f = new UniqueRef<IFile>();
                fs.OpenFile(ref f.Ref, de.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
                f.Get.GetSize(out long n).ThrowIfFailure();
                if (n < 0x20 || n > (16 << 20)) throw new PackageDamaged("invalid CNMT size");
                byte[] v = new byte[n]; f.Get.Read(out long read, 0, v, ReadOption.None).ThrowIfFailure();
                if (read != n) throw new PackageDamaged("incomplete CNMT");
                records.Add((nca.Header.TitleId, v));
            }
        }
        return records;
    }

    static int SeparatePrograms(KeySet ks, string basePath, string updatePath, string outDir, string cmpDir,
        bool manifest, string verifyRomfs, uint? version, ulong? program) {
        var baseNames = new Dictionary<Nca, string>();
        var baseRecords = ReadNamedMetadata(ks, basePath, baseNames, outDir == null);
        if (updatePath == "-") {
            if (baseRecords.Any(r => r.Bytes[0xC] == 0x81))
                throw new PackageDamaged("base contains embedded patch metadata; use merged program selection");
            if (outDir == null) return PrintProgramInventory(baseRecords, baseNames);
        }
        var updateNames = new Dictionary<Nca, string>();
        var updateRecords = updatePath == "-" ? null : ReadNamedMetadata(ks, updatePath, updateNames, outDir == null);
        if (outDir == null) return PrintSeparateProgramInventory(baseRecords, baseNames, updateRecords, updateNames);
        if (!program.HasValue || !version.HasValue)
            throw new PackageDamaged("program extraction requires explicit program and version");
        var selection = SelectSeparateProgram(baseRecords, baseNames, updateRecords, updateNames, program.Value, version.Value);
        var neededBase = new List<Nca>();
        if (selection.Base != null) neededBase.Add(selection.Base);
        var neededUpdate = new List<Nca>();
        if (selection.Update != null) neededUpdate.Add(selection.Update);
        if (selection.Control != null)
            (baseNames.ContainsKey(selection.Control) ? neededBase : neededUpdate).Add(selection.Control);
        RequireKeys(new[] { neededBase.Count == 0 ? null : MissingKey(ks, neededBase, basePath),
                            neededUpdate.Count == 0 ? null : MissingKey(ks, neededUpdate, updatePath) });
        return ExtractSelectedProgram(selection, program.Value, version.Value, outDir, cmpDir, manifest, verifyRomfs);
    }

    static int Merged(KeySet ks, string path, string outDir, string cmpDir, bool manifest, string verifyRomfs, uint? version, bool programInventory = false, ulong? selectedProgram = null) {
        var names = new Dictionary<Nca, string>();
        var rawMetas = ReadNamedMetadata(ks, path, names, outDir == null);
        if (programInventory) return PrintProgramInventory(rawMetas, names);
        if (selectedProgram.HasValue) {
            if (!version.HasValue || outDir == null)
                throw new PackageDamaged("program selection requires an explicit version and output directory");
            var selection = SelectProgram(rawMetas, names, selectedProgram.Value, version.Value);
            var needed = new List<Nca>();
            if (selection.Base != null) needed.Add(selection.Base);
            if (selection.Update != null) needed.Add(selection.Update);
            if (selection.Control != null) needed.Add(selection.Control);
            RequireKeys(new[] { MissingKey(ks, needed, path) });
            return ExtractSelectedProgram(selection, selectedProgram.Value, version.Value, outDir, cmpDir, manifest, verifyRomfs);
        }
        var metas = new List<Cnmt>();
        foreach (var r in rawMetas) {
            var meta = new Cnmt(new MemoryStream(r.Bytes));
            if (meta.TitleId != r.Title) { Console.Error.WriteLine("[RED] CNMT title does not match its NCA"); return 4; }
            metas.Add(meta);
            Console.WriteLine($"content meta {meta.TitleId:x16} type {meta.Type} version {meta.TitleVersion.Version}");
        }
        var apps = metas.Where(m => m.Type == ContentMetaType.Application).ToArray();
        if (apps.Length != 1) { Console.Error.WriteLine("[RED] merged dump must hold exactly one application content meta"); return 4; }
        var app = apps[0];
        var patches = metas.Where(m => m.Type == ContentMetaType.Patch && m.TitleId == (app.TitleId | 0x800)).OrderByDescending(m => m.TitleVersion.Version).ToArray();
        if (patches.GroupBy(m => m.TitleVersion.Version).Any(g => g.Count() != 1)) {
            Console.Error.WriteLine("[RED] ambiguous duplicate patch CNMT versions"); return 4;
        }
        // Inventory mode reads the same strict metadata as extraction. It never
        // opens a program filesystem or creates a RomFS/ExeFS output.
        if (outDir == null) {
            var baseNca = ContentOf(app, LibHac.Ncm.ContentType.Program, names, app.TitleId);
            if (baseNca == null || IsPatch(baseNca)) {
                Console.Error.WriteLine("[RED] merged base CNMT does not resolve to program-0"); return 4;
            }
            if (patches.Length == 0 || patches.Any(m => m.TitleVersion.Version == 0 ||
                ContentOf(m, LibHac.Ncm.ContentType.Program, names, app.TitleId) is not Nca n || n == baseNca)) {
                Console.Error.WriteLine("[RED] merged patch CNMT does not resolve to unique program-0 content"); return 4;
            }
            Console.WriteLine($"merged {app.TitleId:X16} 0");
            foreach (var m in patches)
                Console.WriteLine($"merged {app.TitleId:X16} {m.TitleVersion.Version}");
            return 0;
        }
        var patch = version == 0 ? null : patches.FirstOrDefault(m => version == null || m.TitleVersion.Version == version);
        if (version.HasValue && version.Value != 0 && patch == null) {
            Console.Error.WriteLine($"[RED] {Path.GetFileName(path)} does not hold requested update v{version.Value}"); return 4;
        }
        Nca baseProg = ContentOf(app, LibHac.Ncm.ContentType.Program, names, app.TitleId);
        Nca updProg = ContentOf(patch, LibHac.Ncm.ContentType.Program, names, app.TitleId);
        Nca ctrl = ContentOf(patch ?? app, LibHac.Ncm.ContentType.Control, names, app.TitleId);
        if (baseProg == null || IsPatch(baseProg) || (patch != null && (updProg == null || updProg == baseProg))) {
            Console.Error.WriteLine("[RED] selected CNMT does not resolve to a unique base/update program-0 NCA"); return 4;
        }
        if (ctrl == null && patch != null && !patch.ContentEntries.Any(c => c.Type == LibHac.Ncm.ContentType.Control))
            ctrl = ContentOf(app, LibHac.Ncm.ContentType.Control, names, app.TitleId);
        if ((patch ?? app).ContentEntries.Any(c => c.Type == LibHac.Ncm.ContentType.Control) && ctrl == null) {
            Console.Error.WriteLine("[RED] selected CNMT does not resolve to its program-0 control NCA"); return 4;
        }
        var selected = new List<Nca> { baseProg };
        if (updProg != null) selected.Add(updProg);
        if (ctrl != null) selected.Add(ctrl);
        RequireKeys(new[] { MissingKey(ks, selected, path) });
        Console.WriteLine($"selected content version v{(patch == null ? 0 : patch.TitleVersion.Version)}");
        return ExtractTitles(baseProg, updProg, ctrl, outDir, cmpDir, manifest, verifyRomfs);
    }

    // Icon: the control data holds one 256x256 JPEG per language (/icon_<language>.dat). Use the English one (American, then British); if neither exists, take the first in NACP language order
    static readonly string[] IconLangs = { "AmericanEnglish", "BritishEnglish", "Japanese", "French", "German", "LatinAmericanSpanish", "Spanish", "Italian",
                                           "Dutch", "CanadianFrench", "Portuguese", "Russian", "Korean", "TraditionalChinese", "SimplifiedChinese", "BrazilianPortuguese" };
    static (byte[], string) Icon(Nca ctrl) {
        IFileSystem fs = ctrl.OpenFileSystem(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
        foreach (string lang in IconLangs) {
            using var f = new UniqueRef<IFile>();
            if (fs.OpenFile(ref f.Ref, $"/icon_{lang}.dat".ToU8Span(), OpenMode.Read).IsFailure()) continue;
            f.Get.GetSize(out long n).ThrowIfFailure();
            byte[] v = new byte[n]; f.Get.Read(out _, 0, v, ReadOption.None).ThrowIfFailure();
            return (v, lang);
        }
        return (null, null);
    }
    static byte[] Nacp(Nca ctrl) {   // the whole control.nacp (0x4000 bytes)
        IFileSystem fs = ctrl.OpenFileSystem(NcaSectionType.Data, IntegrityCheckLevel.ErrorOnInvalid);
        using var f = new UniqueRef<IFile>();
        fs.OpenFile(ref f.Ref, "/control.nacp".ToU8Span(), OpenMode.Read).ThrowIfFailure();
        f.Get.GetSize(out long n).ThrowIfFailure();
        byte[] v = new byte[n]; f.Get.Read(out _, 0, v, ReadOption.None).ThrowIfFailure();
        return v;
    }
    // Game name: the NACP starts with 16 language entries of 0x300 bytes each (name 0x200 + publisher 0x100); take the first non-empty one (0 = American English); DisplayVersion is at 0x3060
    //   NACPs from newer SDKs (such as Mario 1.2.1) compress these 0x3000 bytes: a u16 size + raw deflate, inflating to 32 languages × 0x300. LibHac 0.19 does not know this, so it is decoded here
    static string TitleName(byte[] nacp) {
        byte[] t = nacp; int n = nacp[0] | nacp[1] << 8;
        if (n > 0 && n <= 0x2ffe) try {
            using var z = new System.IO.Compression.DeflateStream(new MemoryStream(nacp, 2, n), System.IO.Compression.CompressionMode.Decompress);
            var m = new MemoryStream(); z.CopyTo(m);
            if (m.Length == 0x6000) t = m.ToArray();   // a wrong length means an uncompressed name that happened to inflate
        } catch (InvalidDataException) { }   // not compressed
        for (int i = 0; i < (t == nacp ? 16 : 32); i++) {
            int z = Array.IndexOf(t, (byte)0, i * 0x300, 0x200), len = (z < 0 ? i * 0x300 + 0x200 : z) - i * 0x300;
            if (len > 0) return System.Text.Encoding.UTF8.GetString(t, i * 0x300, len);
        }
        return "";
    }

    // Copy out file by file; files identical to the same path in the compare dir become APFS clones instead
    static void Copy(IFileSystem fs, string dst, string cmpDir) {
        long n = 0, cloned = 0, bytes = 0, written = 0; byte[] buf = new byte[4 << 20], cb = new byte[4 << 20];
        foreach (DirectoryEntryEx e in fs.EnumerateEntries("*", SearchOptions.RecurseSubdirectories)) {
            string rel = e.FullPath.TrimStart('/'), op = Path.Combine(dst, rel);
            if (e.Type == DirectoryEntryType.Directory) { Directory.CreateDirectory(op); continue; }
            Directory.CreateDirectory(Path.GetDirectoryName(op)); n++; bytes += e.Size;
            using var f = new UniqueRef<IFile>();
            fs.OpenFile(ref f.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
            string cp = cmpDir == null ? null : Path.Combine(cmpDir, rel);
            try {
                if (cp != null && File.Exists(cp) && new FileInfo(cp).Length == e.Size && Same(f.Get, cp, e.Size, buf, cb)) {
                    if (File.Exists(op)) File.Delete(op);
                    if (clonefile(cp, op, 0) != 0) throw new IOException($"clonefile {cp} → {op} failed: errno {Marshal.GetLastWin32Error()}");
                    cloned++; continue;
                }
                Write(f.Get, op, e.Size, buf);
            } catch (HorizonResultException x) when (HashError(x)) {
                File.Delete(op);
                Console.WriteLine($"[WARN] integrity read failed: {e.FullPath}: {x.Message}");
                bool retried = false;
                if (g_retry != null) {
                    var resources = new List<IDisposable>();
                    try {
                        using var retryFs = g_retry(resources);
                        using var rf = new UniqueRef<IFile>();
                        retryFs.OpenFile(ref rf.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
                        rf.Get.GetSize(out long retrySize).ThrowIfFailure();
                        if (retrySize != e.Size) throw new InvalidDataException($"retry size changed: {e.FullPath}");
                        Write(rf.Get, op, e.Size, new byte[64 << 10]);
                        retried = true;
                        Console.WriteLine($"[INFO] integrity verified on retry: {e.FullPath}");
                    } catch (HorizonResultException again) when (HashError(again)) {
                        File.Delete(op);
                        Console.WriteLine($"[WARN] verified retry failed: {e.FullPath}: {again.Message}");
                    } finally {
                        for (int i = resources.Count - 1; i >= 0; i--) resources[i].Dispose();
                    }
                }
                if (!retried) {
                    g_damaged.Add(e.FullPath);
                    if (g_lenient == null || !(g_allow || (g_allowMedia && IsRecoverableMedia(e.FullPath)))) {
                        g_unrecovered = true; continue;
                    }
                    g_lenientFs ??= g_lenient();
                    using var lf = new UniqueRef<IFile>();
                    g_lenientFs.OpenFile(ref lf.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
                    lf.Get.GetSize(out long lenientSize).ThrowIfFailure();
                    if (lenientSize != e.Size) throw new InvalidDataException($"recovery size changed: {e.FullPath}");
                    Write(lf.Get, op, e.Size, buf);
                    g_mediaWarnings.Add(e.FullPath);
                    Console.WriteLine($"[WARN] unverified media/data retained by explicit override: {e.FullPath}");
                }
            }
            written += e.Size;
        }
        Console.WriteLine($"{dst}: {n} files {bytes / 1048576.0:F1} MB, {cloned} identical to the compare dir (cloned), {written / 1048576.0:F1} MB newly written");
    }
    static void Write(IFile f, string op, long size, byte[] buf) {
        using var o = File.Create(op);
        for (long off = 0; off < size;) {
            f.Read(out long got, off, buf.AsSpan(0, (int)Math.Min(buf.Length, size - off)), ReadOption.None).ThrowIfFailure();
            if (got <= 0) throw new IOException($"cannot read @{off}");
            o.Write(buf, 0, (int)got); off += got;
        }
    }
    // List the RomFS only (path, size, first 32 bytes) without writing game files
    static void Manifest(IFileSystem fs, string path) {
        long n = 0, bytes = 0; byte[] h = new byte[32];
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        using var o = new StreamWriter(path);
        o.WriteLine("# path\tbytes\tfirst 32 bytes (hex)");
        foreach (DirectoryEntryEx e in fs.EnumerateEntries("*", SearchOptions.RecurseSubdirectories)) {
            if (e.Type == DirectoryEntryType.Directory) continue;
            using var f = new UniqueRef<IFile>();
            fs.OpenFile(ref f.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
            long got = 0; int want = (int)Math.Min(h.Length, e.Size);
            try { if (want > 0) f.Get.Read(out got, 0, h.AsSpan(0, want), ReadOption.None).ThrowIfFailure(); }
            catch (HorizonResultException x) when (HashError(x)) { g_damaged.Add(e.FullPath); g_unrecovered = !g_allow; got = 0; }   // the survey goes on; the file is listed as damaged
            o.WriteLine($"{e.FullPath}\t{e.Size}\t{Convert.ToHexString(h, 0, (int)got).ToLowerInvariant()}");
            n++; bytes += e.Size;
        }
        Console.WriteLine($"{path}: RomFS {n} files {bytes / 1048576.0:F1} MB (manifest only)");
    }
    // All files must match the input NSP; matching sizes and prefix bytes is not enough.
    static void VerifyRomFS(IFileSystem fs, string prior) {
        string root = Path.GetFullPath(prior).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
        if (!Directory.Exists(prior) || (File.GetAttributes(prior) & FileAttributes.ReparsePoint) != 0)
            throw new InvalidDataException($"previous RomFS is missing or a symlink: {prior}");
        var found = new HashSet<string>(StringComparer.Ordinal);
        long bytes = 0;
        var buf = new byte[4 << 20];
        var cmp = new byte[4 << 20];
        foreach (DirectoryEntryEx e in fs.EnumerateEntries("*", SearchOptions.RecurseSubdirectories)) {
            if (e.Type == DirectoryEntryType.Directory) continue;
            string rel = e.FullPath.TrimStart('/').Replace('\\', '/');
            string existing = Path.GetFullPath(Path.Combine(prior, rel));
            if (rel.Length == 0 || !existing.StartsWith(root, StringComparison.Ordinal)
                || !File.Exists(existing) || new FileInfo(existing).Length != e.Size)
                throw new InvalidDataException($"prior RomFS missing or different file: {rel}");
            for (string p = Path.GetDirectoryName(existing); p != null && p.Length >= root.Length; p = Path.GetDirectoryName(p)) {
                if ((File.GetAttributes(p) & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException($"prior RomFS contains a symlink: {rel}");
            }
            if ((File.GetAttributes(existing) & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException($"prior RomFS contains a symlink: {rel}");
            using var f = new UniqueRef<IFile>();
            fs.OpenFile(ref f.Ref, e.FullPath.ToU8Span(), OpenMode.Read).ThrowIfFailure();
            if (!Same(f.Get, existing, e.Size, buf, cmp))
                throw new InvalidDataException($"prior RomFS bytes differ from NSP: {rel}");
            found.Add(rel);
            bytes += e.Size;
        }
        foreach (string file in Directory.EnumerateFiles(prior, "*", System.IO.SearchOption.AllDirectories)) {
            string rel = Path.GetRelativePath(prior, file).Replace('\\', '/');
            if (!found.Remove(rel)) throw new InvalidDataException($"unexpected file in prior RomFS: {rel}");
        }
        if (found.Count != 0) throw new InvalidDataException("prior RomFS inventory incomplete");
        Console.WriteLine($"verified previous RomFS byte-for-byte: {bytes / 1048576.0:F1} MB, no copy");
    }

    static bool Same(IFile f, string path, long size, byte[] buf, byte[] cb) {
        using var c = File.OpenRead(path);
        for (long off = 0; off < size;) {
            int want = (int)Math.Min(buf.Length, size - off);
            f.Read(out long got, off, buf.AsSpan(0, want), ReadOption.None).ThrowIfFailure();
            c.ReadExactly(cb, 0, (int)got);
            if (!buf.AsSpan(0, (int)got).SequenceEqual(cb.AsSpan(0, (int)got))) return false;
            off += got;
        }
        return true;
    }
}
