// Real LibHac storage and synthetic containers under the production error boundary; no keys or game data.
using System;
using System.IO;
using System.Reflection;
using System.Runtime.ExceptionServices;
using LibHac;
using LibHac.Fs;
using LibHac.Common.Keys;
using LibHac.Tools.FsSystem.NcaUtils;
using LibHac.FsSystem;
using LibHac.Tools.FsSystem;
using LibHac.Tools.FsSystem.RomFs;
using Path = System.IO.Path;
using CheckedStorage = LibHac.Tools.FsSystem.IntegrityVerificationStorage;

static class IntegrityFixture {
    const BindingFlags Hidden = BindingFlags.Static | BindingFlags.NonPublic;
    static object Call(string name, params object[] args) {
        try { return typeof(P).GetMethod(name, Hidden).Invoke(null, args); }
        catch (TargetInvocationException e) { ExceptionDispatchInfo.Capture(e.InnerException).Throw(); throw; }
    }
    static void Set(string name, object value) => typeof(P).GetField(name, Hidden).SetValue(null, value);
    static int Boundary(Func<int> body) {
        // Before the fix there is no boundary: the same LibHac failure escapes to the process.
        return typeof(P).GetMethod("Run", Hidden) == null ? body() : (int)Call("Run", body);
    }
    static CheckedStorage Checked(byte[] bytes, byte[] hashes, int block = 512) {
        var info = new IntegrityVerificationInfo { Data = new MemoryStorage(bytes), BlockSize = block, Type = IntegrityStorageType.RomFs };
        return new CheckedStorage(info, new MemoryStorage(hashes), IntegrityCheckLevel.ErrorOnInvalid, false);
    }
    static byte[] Payload() { var b = new byte[8192]; for (int i = 0; i < b.Length; i++) b[i] = (byte)(i * 17 + 3); return b; }
    static int CopyCase(string mode, string output) {
        var builder = new RomFsBuilder();
        string filename = mode == "copy-media" ? "/Movie/sample.webm" : "/sample.bin";
        builder.AddFile(filename, new StorageFile(new MemoryStorage(Payload()), OpenMode.Read));
        using var image = builder.Build(); image.GetSize(out long size).ThrowIfFailure();
        var raw = new byte[(size + 511) & ~511L]; image.Read(0, raw.AsSpan(0, (int)size)).ThrowIfFailure();
        var hashes = new byte[raw.Length / 512 * 32];
        using (var writer = Checked(raw, hashes))
            for (int i = 0; i < raw.Length; i += 512) writer.Write(i, raw.AsSpan(i, 512)).ThrowIfFailure();
        var clean = (byte[])raw.Clone();
        if (mode != "copy") raw[BitConverter.ToInt64(raw, 0x48) + 4096] ^= 1; // file data only; header and directory tables remain verified
        Set("g_allow", mode == "copy-allow");
        Set("g_allowMedia", mode == "copy-media" || mode == "copy-nonmedia");
        if (mode == "copy-retry") Set("g_retry", (Func<System.Collections.Generic.List<IDisposable>, LibHac.Fs.Fsa.IFileSystem>)(_ => new RomFsFileSystem(new CachedStorage(Checked(clean, hashes), 4, true))));
        if (mode == "copy-media" || mode == "copy-nonmedia") Set("g_retry", (Func<System.Collections.Generic.List<IDisposable>, LibHac.Fs.Fsa.IFileSystem>)(_ => new RomFsFileSystem(new CachedStorage(Checked(raw, hashes), 4, true))));
        Set("g_lenient", (Func<LibHac.Fs.Fsa.IFileSystem>)(() => new RomFsFileSystem(new MemoryStorage(raw))));
        using var storage = Checked(raw, hashes); using var cache = new CachedStorage(storage, 4, true);
        using var fs = new RomFsFileSystem(cache);
        Call("Copy", fs, output, null);
        return (int)Call("Damaged");
    }
    static int NcaCase(string mode, string output) {
        // An ordinary PFS0 around artificial bytes: reproduce LibHac's actual header rejection through OpenNsp.
        string input = Path.Combine(Path.GetDirectoryName(output), mode + " container's sample.nsp");
        byte[] name = System.Text.Encoding.ASCII.GetBytes("header-entry.nca\0"), header = new byte[0xc00];
        if (mode == "nca-readable") System.Text.Encoding.ASCII.GetBytes("NCA3").CopyTo(header, 0x200); // a readable, unencrypted header; no filesystem is opened
        using (var w = new BinaryWriter(File.Create(input))) {
            w.Write(System.Text.Encoding.ASCII.GetBytes("PFS0")); w.Write(1); w.Write(name.Length); w.Write(0);
            w.Write(0L); w.Write((long)header.Length); w.Write(0); w.Write(0); w.Write(name); w.Write(header);
        }
        Set("g_allow", mode == "nca-allow");
        var ncas = (System.Collections.ICollection)Call("OpenNsp", new KeySet(), input);
        return ncas.Count == 1 ? 0 : 92;
    }
    static byte[] Container(string magic, string name, byte[] data) {
        using var stream = new MemoryStream(); using var w = new BinaryWriter(stream);
        byte[] names = System.Text.Encoding.ASCII.GetBytes(name + "\0");
        w.Write(System.Text.Encoding.ASCII.GetBytes(magic)); w.Write(1); w.Write(names.Length); w.Write(0);
        w.Write(0L); w.Write((long)data.Length); w.Write(0); w.Write(0);
        if (magic == "HFS0") w.Write(new byte[0x28]);
        w.Write(names); w.Write(data); return stream.ToArray();
    }
    static int NczCase(string mode, string output) {
        string input = Path.Combine(Path.GetDirectoryName(output), mode + ".nsz");
        byte[] nca = new byte[mode == "ncz-short" ? 0x3000 : 0x4010];
        System.Text.Encoding.ASCII.GetBytes("NCA3").CopyTo(nca, 0x200);
        if (mode == "ncz-meta") nca[0x205] = (byte)NcaContentType.Meta;
        byte[] bytes = Container("PFS0", "fixture.ncz", nca);
        File.WriteAllBytes(input, bytes);
        // The ordinary path must never admit an NCZ header as real game data.
        var ordinary = (System.Collections.Generic.List<Nca>)Call("OpenNsp", new KeySet(), input);
        if (ordinary.Count != 0) return 92;
        var names = new System.Collections.Generic.Dictionary<Nca, string>();
        var ncas = (System.Collections.Generic.List<Nca>)Call("OpenNamedNsp", new KeySet(), input, names, true);
        if (ncas.Count != 1 || names[ncas[0]] != "fixture.ncz") return 93;
        ncas[0].BaseStorage.GetSize(out long size).ThrowIfFailure();
        return size == 0x4000 && File.ReadAllBytes(input).AsSpan().SequenceEqual(bytes) ? 0 : 94;
    }
    static int PfsCase(string mode, string output) {
        string input = Path.Combine(Path.GetDirectoryName(output), mode + ".nsp");
        byte[] nca = new byte[0x1400]; System.Text.Encoding.ASCII.GetBytes("NCA3").CopyTo(nca, 0x200);
        byte[] payload = System.Text.Encoding.ASCII.GetBytes("unchanged NCA payload");
        payload.CopyTo(nca, 0xc00);
        byte[] original = Container("PFS0", "fixture.nca", nca);
        int end = 40 + BitConverter.ToInt32(original, 8);
        byte[] bytes = original;
        if (mode == "pfs-no-nul") {
            bytes = new byte[original.Length - 1];
            original.AsSpan(0, end - 1).CopyTo(bytes);
            original.AsSpan(end).CopyTo(bytes.AsSpan(end - 1));
            BitConverter.GetBytes(end - 41).CopyTo(bytes, 8);
        } else if (mode == "pfs-truncated") bytes = original[..^1];
        else if (mode == "pfs-offset-overflow") BitConverter.GetBytes(ulong.MaxValue).CopyTo(bytes, 16);
        else if (mode == "pfs-name-range") BitConverter.GetBytes(uint.MaxValue).CopyTo(bytes, 32);
        else if (mode == "pfs-header-limit") BitConverter.GetBytes(uint.MaxValue).CopyTo(bytes, 4);
        else if (mode == "pfs-short") bytes = original[..8];
        File.WriteAllBytes(input, bytes);
        Set("g_allow", true); // structural corruption must never be excused
        var ncas = (System.Collections.Generic.List<Nca>)Call("OpenNsp", new KeySet(), input);
        if (ncas.Count != 1) return 92;
        if (mode == "pfs-fresh-retry") {
            var resources = new System.Collections.Generic.List<IDisposable>();
            try {
                var reopened = (Nca)Call("ReopenNca", ncas[0], resources);
                if (ReferenceEquals(reopened, ncas[0]) || ReferenceEquals(reopened.BaseStorage, ncas[0].BaseStorage)) return 95;
                byte[] retryBytes = new byte[payload.Length];
                reopened.BaseStorage.Read(0xc00, retryBytes).ThrowIfFailure();
                if (!retryBytes.AsSpan().SequenceEqual(payload)) return 96;
            } finally {
                for (int i = resources.Count - 1; i >= 0; i--) resources[i].Dispose();
            }
        }
        GC.Collect(); GC.WaitForPendingFinalizers();
        byte[] got = new byte[payload.Length]; ncas[0].BaseStorage.Read(0xc00, got).ThrowIfFailure();
        return got.AsSpan().SequenceEqual(payload) && File.ReadAllBytes(input).AsSpan().SequenceEqual(bytes) ? 0 : 93;
    }
    static int CardCase(string mode, string output) {
        string input = Path.Combine(Path.GetDirectoryName(output), mode + ".bin");
        byte[] nca = new byte[0x1400]; System.Text.Encoding.ASCII.GetBytes("NCA3").CopyTo(nca, 0x200);
        byte[] payload = System.Text.Encoding.ASCII.GetBytes("card storage stays readable after OpenNsp"); payload.CopyTo(nca, 0xc00);
        byte[] container;
        if (mode == "card-nsp") {
            container = Container("PFS0", "fixture.nca", nca);
            foreach (int at in new[] { 0x100, 0x1100 }) System.Text.Encoding.ASCII.GetBytes("HEAD").CopyTo(container, at); // payload decoys, not card headers
        } else if (mode == "card-small-nsp") container = Container("PFS0", "empty.bin", Array.Empty<byte>());
        else if (mode == "card-short") { container = new byte[0x1102]; container[0x1100] = (byte)'H'; container[0x1101] = (byte)'E'; }
        else {
            byte[] root = Container("HFS0", "secure", Container("HFS0", "fixture.nca", nca));
            int card = mode == "card-prefix" ? 0x1000 : 0;
            container = new byte[card + 0x200 + root.Length];
            System.Text.Encoding.ASCII.GetBytes("HEAD").CopyTo(container, card + 0x100);
            BitConverter.GetBytes(0x200L).CopyTo(container, card + 0x130); root.CopyTo(container, card + 0x200);
        }
        File.WriteAllBytes(input, container);
        var ncas = (System.Collections.Generic.List<Nca>)Call("OpenNsp", new KeySet(), input);
        if (mode == "card-small-nsp") return ncas.Count == 0 ? 0 : 92;
        if (ncas.Count != 1) return 92;
        GC.Collect(); GC.WaitForPendingFinalizers(); // the returned NCA must keep its borrowed card storage view alive
        byte[] got = new byte[payload.Length]; ncas[0].BaseStorage.Read(0xc00, got).ThrowIfFailure();
        return got.AsSpan().SequenceEqual(payload) ? 0 : 93;
    }
    // Synthetic CNMT bytes, not a mock extractor log. Exercise the actual
    // production identity reader with nonzero content/meta counts.
    static int PatchIdentityCase(string mode) {
        const ulong app = 0x010099801C4FA000UL, patch = app | 0x800UL;
        byte[] prefix = new byte[0x38];
        System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(prefix, patch);
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(prefix.AsSpan(8), 131072);
        prefix[0xC] = 0x81;
        System.Buffers.Binary.BinaryPrimitives.WriteUInt16LittleEndian(prefix.AsSpan(0xE), 0x18);
        System.Buffers.Binary.BinaryPrimitives.WriteUInt16LittleEndian(prefix.AsSpan(0x10), 2);
        System.Buffers.Binary.BinaryPrimitives.WriteUInt16LittleEndian(prefix.AsSpan(0x12), 1);
        System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(prefix.AsSpan(0x20), app);
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(prefix.AsSpan(0x2C), 16);
        long size = 0x20 + 0x18 + 2 * 0x38 + 0x10 + 16 + 0x20;
        ulong ncaTitle = patch;
        switch (mode) {
            case "patch-id-short": Array.Resize(ref prefix, 0x28); break;
            case "patch-id-type": prefix[0xC] = 0x80; break;
            case "patch-id-extended": prefix[0xE] = 8; break;
            case "patch-id-tables": size--; break;
            case "patch-id-data": System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(prefix.AsSpan(0x2C), uint.MaxValue); break;
            case "patch-id-header-title": ncaTitle += 0x1000; break;
            case "patch-id-parent": System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(prefix.AsSpan(0x20), app + 0x1000); break;
            case "patch-id-index": System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(prefix.AsSpan(0x20), app + 1); break;
            case "patch-id-zero": System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(prefix.AsSpan(0x20), 0); break;
        }
        var result = ((ulong Title, uint Version, ulong Application))Call("ReadPatchIdentity", prefix, size, ncaTitle);
        Console.WriteLine($"patch {result.Title:X16} {result.Version} {result.Application:X16}");
        return 0;
    }
    static int ProgramInventoryCase(string mode) {
        const ulong app = 0x010099801C4FA000UL;
        var names = new System.Collections.Generic.Dictionary<Nca, string>();
        var records = new System.Collections.Generic.List<(ulong Title, byte[] Bytes)>();
        byte[] Meta(bool patch, uint version, params (int Index, byte Kind, byte Id)[] entries) {
            int extended = patch ? 0x18 : 0x10;
            byte[] bytes = new byte[0x20 + extended + 0x38 * entries.Length + 0x20];
            ulong tid = patch ? app | 0x800UL : app;
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes, tid);
            System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(8), version);
            bytes[0xC] = patch ? (byte)0x81 : (byte)0x80;
            bytes[0xE] = (byte)extended;
            System.Buffers.Binary.BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(0x10), (ushort)entries.Length);
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes.AsSpan(0x20), patch ? app : app | 0x800UL);
            for (int i = 0; i < entries.Length; i++) {
                int at = 0x20 + extended + i * 0x38;
                bytes[at + 0x20] = entries[i].Id;
                bytes[at + 0x36] = entries[i].Kind;
                bytes[at + 0x37] = (byte)entries[i].Index;
            }
            return bytes;
        }
        byte prog = (byte)LibHac.Ncm.ContentType.Program, ctrl = (byte)LibHac.Ncm.ContentType.Control;
        void Add(byte id, int index, NcaContentType kind, string ext = ".nca") {
            byte[] header = new byte[0xc00];
            System.Text.Encoding.ASCII.GetBytes("NCA3").CopyTo(header, 0x200);
            header[0x205] = (byte)kind;
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(header.AsSpan(0x210), app + (ulong)index);
            byte[] contentId = new byte[16]; contentId[0] = id;
            names.Add(new Nca(new KeySet(), new MemoryStorage(header)), Convert.ToHexString(contentId) + ext);
        }
        Add(1, 0, NcaContentType.Program);
        Add(2, 1, NcaContentType.Program);
        Add(3, 0, NcaContentType.Control);
        Add(4, 0, NcaContentType.Program, ".ncz");
        if (mode != "program-meta-missing")
            Add(5, mode == "program-meta-wrong-title" ? 3 : 2, NcaContentType.Program);
        Add(6, 2, mode == "program-meta-wrong-type" ? NcaContentType.Program : NcaContentType.Control);
        if (mode == "program-meta-ambiguous") Add(4, 0, NcaContentType.Program);
        byte[] baseBytes = mode == "program-meta-no-launcher"
            ? Meta(false, 0, (1, prog, 2))
            : Meta(false, 0, (0, prog, 1), (1, prog, 2), (0, ctrl, 3));
        records.Add((app, baseBytes));
        if (mode != "program-meta-base") {
            byte[] patch = mode == "program-meta-duplicate-slot"
                ? Meta(true, 131072, (0, prog, 4), (0, prog, 1))
                : Meta(true, 131072, (0, prog, 4), (2, prog, 5), (2, ctrl, 6));
            if (mode == "program-meta-truncated") Array.Resize(ref patch, patch.Length - 1);
            records.Add((app | 0x800UL, patch));
            if (mode == "program-meta-duplicate-version") records.Add((app | 0x800UL, patch));
        }
        if (mode.StartsWith("program-separate")) {
            var baseNames = new System.Collections.Generic.Dictionary<Nca, string>();
            var updateNames = new System.Collections.Generic.Dictionary<Nca, string>();
            foreach (var e in names) {
                if (e.Value.StartsWith("01") || e.Value.StartsWith("02") || e.Value.StartsWith("03"))
                    baseNames.Add(e.Key, e.Value);
                else updateNames.Add(e.Key, e.Value);
            }
            var baseRecords = records.GetRange(0, 1);
            var updateRecords = records.GetRange(1, records.Count - 1);
            // Even a correctly named NCA in the wrong source cannot satisfy
            // the selected patch. A duplicate across sources is not ambiguous.
            foreach (var e in updateNames)
                if (e.Value.StartsWith("04")) { baseNames.Add(e.Key, e.Value); break; }
            if (mode == "program-separate-missing") {
                Nca remove = null;
                foreach (var e in updateNames) if (e.Value.StartsWith("04")) remove = e.Key;
                updateNames.Remove(remove);
            }
            if (mode == "program-separate-foreign")
                System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(updateRecords[0].Bytes.AsSpan(0x20), app + 0x1000);
            if (mode == "program-separate-duplicate") updateRecords.Add(updateRecords[0]);
            if (mode == "program-separate-combined") baseRecords.Add(updateRecords[0]);
            if (mode == "program-separate-base-in-update") updateRecords.Add(baseRecords[0]);
            if (mode == "program-separate-patched" || mode == "program-separate-base-only") {
                ulong program = mode == "program-separate-patched" ? app : app + 1;
                var selection = ((Nca Base, Nca Update, Nca Control))Call("SelectSeparateProgram",
                    baseRecords, baseNames, updateRecords, updateNames, program, 131072U);
                string Id(Nca n) => n == null ? "-" : names[n].Substring(0, 2);
                Console.WriteLine($"selection {Id(selection.Base)} {Id(selection.Update)} {Id(selection.Control)}");
                return 0;
            }
            return (int)Call("PrintSeparateProgramInventory", baseRecords, baseNames, updateRecords, updateNames);
        }
        if (mode.StartsWith("program-select")) {
            ulong program = mode == "program-select-foreign" ? app + 0x1000 :
                mode == "program-select-missing" ? app + 7 :
                mode.StartsWith("program-select-update-only") ? app + 2 :
                mode == "program-select-patched" ? app : app + 1;
            uint version = mode == "program-select-base" ? 0U :
                mode == "program-select-version" ? 65536U : 131072U;
            var result = ((Nca Base, Nca Update, Nca Control))Call("SelectProgram", records, names, program, version);
            // Metadata selection alone is permitted, but a header-only NCA
            // cannot prove executable independence or publish a receipt.
            if (mode == "program-select-update-only")
                Call("VerifyStandaloneUpdate", result.Update);
            if (mode == "program-select-update-only-recovery") {
                Set("g_allowMedia", true);
                Call("VerifyStandaloneUpdate", result.Update);
            }
            string Id(Nca n) => n == null ? "-" : names[n].Substring(0, 2);
            Console.WriteLine($"selection {Id(result.Base)} {Id(result.Update)} {Id(result.Control)}");
            return 0;
        }
        return (int)Call("PrintProgramInventory", records, names);
    }
    static int Main(string[] args) {
        try {
            var mode = args[0];
            if (mode == "usage") return (int)Call("Main", (object)Array.Empty<string>());
            return Boundary(() => {
                if (mode.StartsWith("copy")) return CopyCase(mode, args[1]);
                if (mode.StartsWith("nca")) return NcaCase(mode, args[1]);
                if (mode.StartsWith("patch-id")) return PatchIdentityCase(mode);
                if (mode.StartsWith("program-meta") || mode.StartsWith("program-select") || mode.StartsWith("program-separate")) return ProgramInventoryCase(mode);
                if (mode == "separate-usage")
                    return (int)Call("Main", (object)new[] { "missing.keys", "--program-extract", "base.nsp", "update.nsp", args[1], "--version", "131072" });
                if (mode == "program-usage")
                    return (int)Call("Main", (object)new[] { "missing.keys", "--merged", "missing.nsp", args[1], "--program", "010099801C4FA001" });
                // Exercise the production error boundary with no copyrighted data or real key material.
                if (mode == "keys-required") {
                    Call("RequireKeys", new (int Rev, string Key, string File)?[] {
                        (15, "key_area_key_application_0f", "update.nsp") });
                    return 0;
                }
                if (mode == "keys-ticket") {
                    Call("RequireKeys", new (int Rev, string Key, string File)?[] {
                        (-1, "a title key (the NSP has no matching common ticket)", "update.nsp") });
                    return 0;
                }
                if (mode == "keys-ready") {
                    Call("RequireKeys", new (int Rev, string Key, string File)?[] { null });
                    return 0;
                }
                if (mode == "invalid-data") throw new InvalidDataException("unrelated parser sentinel");
                if (mode.StartsWith("card")) return CardCase(mode, args[1]);
                if (mode.StartsWith("pfs-")) return PfsCase(mode, args[1]);
                if (mode.StartsWith("ncz-")) return NczCase(mode, args[1]);
                if (mode == "io") throw new IOException("file access sentinel");
                if (mode == "other-result") throw new LibHac.Common.HorizonResultException(new Result(2, 1));
                if (mode == "other-module") throw new LibHac.Common.HorizonResultException(new Result(3, 4604));
                if (mode == "outside-range") throw new LibHac.Common.HorizonResultException(new Result(2, 4700));
                Set("g_allow", mode == "fatal-allow");
                var hashes = new byte[32]; Array.Fill(hashes, (byte)1);
                using var storage = Checked(new byte[4096], hashes, 4096);
                using var cache = new CachedStorage(storage, 4, true);
                using var fs = new RomFsFileSystem(cache); // raises the real 2002-4604 while reading RomfsHeader
                return 0;
            });
        } catch (Exception e) {
            Console.Error.WriteLine("UNHANDLED " + e.GetType().FullName + ": " + e.Message);
            return 91; // make propagation observable without generating a core dump
        }
    }
}
