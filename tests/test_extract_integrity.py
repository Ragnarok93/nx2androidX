# Fatal metadata integrity failures must stop with a useful error, while existing file-level handling remains intact.
import os, shutil, subprocess, sys, tempfile, unittest, xml.etree.ElementTree as ET
from pathlib import Path
from xml.sax.saxutils import escape

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO))
from porter.toolchain import dotnet_sdks

PROJECT = REPO / 'nxnative/dm/tools/nx_extract/nx_extract.csproj'


class ExtractIntegrity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dotnet = shutil.which('dotnet')
        if not cls.dotnet and os.environ.get('DOTNET_ROOT'):
            candidate = Path(os.environ['DOTNET_ROOT']) / ('dotnet.exe' if os.name == 'nt' else 'dotnet')
            if candidate.is_file(): cls.dotnet = str(candidate)
        project = ET.parse(PROJECT).getroot()
        target = project.findtext('./PropertyGroup/TargetFramework')
        major = int(target.removeprefix('net').split('.')[0])
        sdks = dotnet_sdks(cls.dotnet) if cls.dotnet else {}
        matching = [Path(root).parent for version, root in sdks.items() if int(version.split('.')[0]) == major]
        if not matching:
            raise unittest.SkipTest(f'.NET SDK {major} is required')
        if not any(list((root / 'packs/Microsoft.NETCore.App.Ref').glob(f'{major}.*/*/{target}/System.Runtime.dll')) for root in matching):
            raise unittest.SkipTest(f'.NET {major} reference assemblies are required')
        runtimes = subprocess.run([str(cls.dotnet), '--list-runtimes'], capture_output=True, text=True, timeout=30)
        if not any(line.startswith(f'Microsoft.NETCore.App {major}.') for line in runtimes.stdout.splitlines()):
            raise unittest.SkipTest(f'.NET {major} runtime is required')
        version = next(p.attrib['Version'] for p in project.findall('./ItemGroup/PackageReference') if p.attrib['Include'] == 'LibHac')
        packages = Path(os.environ.get('NUGET_PACKAGES', Path.home() / '.nuget/packages'))
        dlls = sorted((packages / 'libhac' / version / 'lib').glob('*/LibHac.dll'))
        if not dlls:
            raise unittest.SkipTest(f'LibHac {version} is not cached; build nx_extract first')
        cls.folder = tempfile.TemporaryDirectory(prefix='nx2a_extract_integrity_')
        cls.addClassCleanup(cls.folder.cleanup)
        cls.work = Path(cls.folder.name)
        cls.env = dict(os.environ, DOTNET_CLI_HOME=str(cls.work / 'cli'), DOTNET_NOLOGO='1', DOTNET_SKIP_FIRST_TIME_EXPERIENCE='1',
                       DOTNET_CLI_TELEMETRY_OPTOUT='1', DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE='true')
        (cls.work / 'NuGet.Config').write_text('<configuration><packageSources><clear /></packageSources></configuration>')
        # Compile the full production source with the exact cached LibHac version; never fetch or install test dependencies.
        (cls.work / 'Fixture.csproj').write_text(f'''<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>
<OutputType>Exe</OutputType><TargetFramework>{target}</TargetFramework><StartupObject>IntegrityFixture</StartupObject>
<AllowUnsafeBlocks>true</AllowUnsafeBlocks><EnableDefaultCompileItems>false</EnableDefaultCompileItems><NuGetAudit>false</NuGetAudit>
</PropertyGroup><ItemGroup><Compile Include="{escape(str(PROJECT.with_name('Program.cs')))}" />
<Compile Include="{escape(str(REPO / 'tests/nx_extract_integrity_fixture.cs'))}" />
<Reference Include="LibHac"><HintPath>{escape(str(dlls[-1]))}</HintPath></Reference></ItemGroup></Project>''')
        built = subprocess.run([str(cls.dotnet), 'build', str(cls.work / 'Fixture.csproj'), '--nologo', '-v:q'],
                               cwd=cls.work, env=cls.env, text=True, capture_output=True, timeout=120)
        if built.returncode: raise AssertionError(built.stdout + built.stderr)
        cls.fixture = cls.work / 'bin/Debug' / target / 'Fixture.dll'

    def run_case(self, mode):
        out = self.work / mode
        result = subprocess.run([str(self.dotnet), str(self.fixture), mode, str(out)], env=self.env, text=True, capture_output=True, timeout=30)
        return result, out

    def test_fatal_metadata_integrity_is_reported_even_with_allow_damaged(self):
        for mode in ('fatal', 'fatal-allow'):
            with self.subTest(mode=mode):
                r, out = self.run_case(mode)
                self.assertEqual(r.returncode, 3, r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertIn('2002-4604', r.stderr)
                self.assertIn('Hash error', r.stderr)
                self.assertNotIn('UNHANDLED', r.stderr)
                self.assertFalse(out.exists())

    def test_nca_header_failure_names_input_and_entry_even_with_allow_damaged(self):
        for mode in ('nca-bad', 'nca-allow'):
            with self.subTest(mode=mode):
                r, out = self.run_case(mode)
                self.assertEqual(r.returncode, 4, r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertIn(str(self.work / (mode + " container's sample.nsp")), r.stderr)
                self.assertIn('header-entry.nca', r.stderr)
                self.assertIn('Unable to decrypt NCA header.', r.stderr)
                self.assertNotIn('UNHANDLED', r.stderr)
                self.assertNotIn('filesystem integrity check', r.stderr)
                self.assertFalse(out.exists())

    def test_readable_nca_header_is_still_opened(self):
        r, _ = self.run_case('nca-readable')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, '')

    def test_unrelated_exceptions_are_not_reclassified(self):
        for mode, kind in (('invalid-data', 'System.IO.InvalidDataException'), ('io', 'System.IO.IOException'), ('other-result', 'HorizonResultException'),
                           ('other-module', 'HorizonResultException'), ('outside-range', 'HorizonResultException')):
            with self.subTest(mode=mode):
                r, _ = self.run_case(mode)
                self.assertEqual(r.returncode, 91)
                self.assertIn('UNHANDLED', r.stderr)
                self.assertIn(kind, r.stderr)
                self.assertNotIn('[RED]', r.stderr)

    def test_missing_update_key_returns_actionable_exit_code_without_abort(self):
        r, _ = self.run_case('keys-required')
        self.assertEqual(r.returncode, 6, r.stderr)
        self.assertIn('[RED]', r.stderr)
        self.assertIn('key_area_key_application_0f', r.stderr)
        self.assertIn('16.0.0', r.stderr)
        self.assertIn('prod.keys', r.stderr)
        self.assertNotIn('UNHANDLED', r.stderr)
        self.assertNotIn(' at P.', r.stderr)

    def test_missing_ticket_does_not_claim_a_newer_master_key_is_needed(self):
        r, _ = self.run_case('keys-ticket')
        self.assertEqual(r.returncode, 6, r.stderr)
        self.assertIn('no matching common ticket', r.stderr)
        self.assertNotIn('firmware', r.stderr)
        self.assertNotIn('UNHANDLED', r.stderr)

    def test_key_preflight_allows_accessible_sections(self):
        r, _ = self.run_case('keys-ready')
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_success_and_usage_statuses_are_preserved(self):
        r, out = self.run_case('copy')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((out / 'sample.bin').read_bytes(), bytes((i * 17 + 3) & 255 for i in range(8192)))
        r, _ = self.run_case('usage')
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertIn('usage: nx_extract', r.stderr)

    def test_patch_cnmt_reads_application_from_extended_header(self):
        r, _ = self.run_case('patch-id-valid')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.strip(), 'patch 010099801C4FA800 131072 010099801C4FA000')

    def test_patch_cnmt_rejects_invalid_identity_and_bounds(self):
        for mode in ('short', 'type', 'extended', 'tables', 'data', 'header-title',
                     'parent', 'index', 'zero'):
            with self.subTest(mode=mode):
                r, out = self.run_case('patch-id-' + mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertNotIn('patch 0100', r.stdout)
                self.assertFalse(out.exists())

    def test_program_metadata_reports_complete_version_snapshots(self):
        from porter.programs import parse_inventory, select_program
        app = 0x010099801C4FA000
        for mode in ('valid', 'base'):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-meta-' + mode)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                inventory = parse_inventory(r.stdout, app)
                self.assertEqual([p.source for p in inventory[0].values()], ['base', 'base'])
                if mode == 'valid':
                    self.assertEqual([p.source for p in inventory[131072].values()],
                                     ['patched', 'base-only', 'update-only'])
                    self.assertEqual(select_program(inventory, 131072, app + 1).index, 1)
                    self.assertEqual(select_program(inventory, 131072, app + 2).source, 'update-only')
                else:
                    self.assertEqual(set(inventory), {0})
                self.assertFalse(out.exists())

    def test_program_metadata_never_publishes_ambiguous_or_invalid_snapshots(self):
        for mode in ('missing', 'wrong-title', 'wrong-type', 'ambiguous',
                     'no-launcher', 'duplicate-slot', 'truncated', 'duplicate-version'):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-meta-' + mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertNotIn('program 0100', r.stdout)
                self.assertFalse(out.exists())

    def test_program_selection_uses_exact_cnmt_content_ids(self):
        for mode, expected in (('base', 'selection 02 - -'),
                               ('base-only', 'selection 02 - -'),
                               ('patched', 'selection 01 04 03'),
                               ('update-only-candidate', 'selection - 05 06')):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-select-' + mode)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(r.stdout.strip(), expected)
                self.assertFalse(out.exists())

    def test_program_selection_refuses_missing_and_unverified_content(self):
        for mode, reason in (('foreign', 'does not belong'),
                             ('missing', 'not present'),
                             ('version', 'version is not present'),
                             ('update-only', 'self-contained'),
                             ('update-only-recovery', 'self-contained')):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-select-' + mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn(reason, r.stderr)
                self.assertNotIn('selection ', r.stdout)
                self.assertFalse(out.exists())
        r, out = self.run_case('program-usage')
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn('explicit --version', r.stderr)
        self.assertFalse(out.exists())

    def test_separate_program_sources_resolve_only_their_own_content(self):
        from porter.programs import parse_inventory
        r, out = self.run_case('program-separate-valid')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        inventory = parse_inventory(r.stdout, 0x010099801C4FA000)
        self.assertEqual([p.source for p in inventory[131072].values()],
                         ['patched', 'base-only', 'update-only'])
        self.assertFalse(out.exists())
        for mode, expected in (('patched', 'selection 01 04 03'),
                               ('base-only', 'selection 02 - -')):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-separate-' + mode)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(r.stdout.strip(), expected)
                self.assertFalse(out.exists())

    def test_separate_program_sources_reject_wrong_source_and_ambiguous_metadata(self):
        for mode in ('missing', 'foreign', 'duplicate', 'combined', 'base-in-update'):
            with self.subTest(mode=mode):
                r, out = self.run_case('program-separate-' + mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertNotIn('program 0100', r.stdout)
                self.assertFalse(out.exists())
        r, out = self.run_case('separate-usage')
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn('--program-extract', r.stderr)
        self.assertFalse(out.exists())

    def test_card_prefix_and_nsp_header_detection(self):
        for mode in ('card', 'card-prefix', 'card-nsp', 'card-small-nsp'):
            with self.subTest(mode=mode):
                r, _ = self.run_case(mode)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r, _ = self.run_case('card-short')
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn('2002-4644', r.stderr)   # an invalid PFS0, never an out-of-range optional card-header read

    def test_ncz_header_is_admitted_only_for_inventory(self):
        r, _ = self.run_case('ncz-header')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        for mode, reason in (('ncz-short', 'truncated NCZ header'), ('ncz-meta', 'compressed metadata')):
            with self.subTest(mode=mode):
                r, out = self.run_case(mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn(reason, r.stderr)
                self.assertFalse(out.exists())

    def test_pfs0_missing_name_terminator_preserves_source_and_payload(self):
        for mode in ('pfs-normal', 'pfs-no-nul', 'pfs-fresh-retry'):
            with self.subTest(mode=mode):
                r, _ = self.run_case(mode)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual('in-memory header' in r.stdout, mode == 'pfs-no-nul')

    def test_pfs0_structural_damage_is_not_repaired(self):
        for mode, reason in (('pfs-truncated', 'outside the package payload'),
                             ('pfs-offset-overflow', 'outside the package payload'),
                             ('pfs-name-range', 'file-name offset'),
                             ('pfs-header-limit', 'file-name table size'),
                             ('pfs-short', 'truncated PFS0 header')):
            with self.subTest(mode=mode):
                r, out = self.run_case(mode)
                self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
                self.assertIn('[RED]', r.stderr)
                self.assertIn(mode + '.nsp', r.stderr)
                self.assertIn(reason, r.stderr)
                self.assertFalse(out.exists())

    def test_verified_retry_recovers_only_after_successful_hash_check(self):
        r, out = self.run_case('copy-retry')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('integrity verified on retry', r.stdout)
        self.assertEqual((out / 'sample.bin').read_bytes(), bytes((i * 17 + 3) & 255 for i in range(8192)))

    def test_media_override_is_limited_and_does_not_accept_other_files(self):
        r, out = self.run_case('copy-media')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('integrity NOT verified', r.stdout)
        self.assertTrue((out / 'Movie/sample.webm').is_file())
        r, out = self.run_case('copy-nonmedia')
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertFalse((out / 'sample.bin').exists())

    def test_file_data_integrity_keeps_existing_allow_damaged_behavior(self):
        r, out = self.run_case('copy-bad')
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn('hash check failed: /sample.bin', r.stdout)
        self.assertFalse((out / 'sample.bin').exists())
        r, out = self.run_case('copy-allow')
        self.assertEqual(r.returncode, 0, r.stderr)
        expected = bytearray((i * 17 + 3) & 255 for i in range(8192)); expected[4096] ^= 1
        self.assertEqual((out / 'sample.bin').read_bytes(), expected)
        self.assertIn('--allow-damaged', r.stdout)


if __name__ == '__main__': unittest.main()
