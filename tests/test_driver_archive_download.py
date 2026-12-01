"""The pinned driver download tolerates expired GitHub asset redirects."""
import hashlib
import importlib.util
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

SPEC = importlib.util.spec_from_file_location('build_assets_driver',
    Path(__file__).resolve().parents[1] / 'packaging/android-apk/build_assets.py')
ASSETS = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ASSETS)


class DriverArchiveDownload(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cache = Path(tmp.name) / 'cache'
        self.cache.mkdir()
        self.out = Path(tmp.name) / 'out'
        self.data = b'pinned driver archive'
        self.local = self.cache / ASSETS.DRIVER_NAME
        self.part = self.local.with_suffix('.part')
        pin = patch.object(ASSETS, 'DRIVER_SHA256', hashlib.sha256(self.data).hexdigest())
        pin.start()
        self.addCleanup(pin.stop)

    def error(self, code):
        return HTTPError(ASSETS.DRIVER_URL, code, 'test failure', {}, None)

    def test_expired_redirect_retries_original_url_and_validates(self):
        with patch('urllib.request.urlopen', side_effect=[self.error(618), io.BytesIO(self.data)]) as request, patch('time.sleep'):
            target = ASSETS.driver_archive(self.cache, self.out)
        self.assertEqual(target.read_bytes(), self.data)
        self.assertEqual(self.local.read_bytes(), self.data)
        self.assertFalse(self.part.exists())
        self.assertEqual(request.call_count, 2)
        first, second = [c.args[0] for c in request.call_args_list]
        self.assertEqual(first.full_url, ASSETS.DRIVER_URL)
        self.assertTrue(second.full_url.startswith(ASSETS.DRIVER_URL + '?'))
        self.assertEqual(second.get_header('Cache-control'), 'no-cache')

    def test_retries_are_bounded_and_leave_no_partial(self):
        with patch('urllib.request.urlopen', side_effect=self.error(618)) as request, patch('time.sleep'):
            with self.assertRaises(HTTPError):
                ASSETS.driver_archive(self.cache, self.out)
        self.assertEqual(request.call_count, 3)
        self.assertFalse(self.part.exists())
        self.assertFalse(self.local.exists())
        self.assertFalse(self.out.exists())

    def test_permanent_http_error_is_not_retried(self):
        with patch('urllib.request.urlopen', side_effect=self.error(404)) as request, patch('time.sleep'):
            with self.assertRaises(HTTPError):
                ASSETS.driver_archive(self.cache, self.out)
        self.assertEqual(request.call_count, 1)
        self.assertFalse(self.part.exists())

    def test_bad_hash_never_published_and_valid_cache_skips_network(self):
        with patch('urllib.request.urlopen', return_value=io.BytesIO(b'bad')) as request, patch('time.sleep'):
            with self.assertRaises(SystemExit):
                ASSETS.driver_archive(self.cache, self.out)
        self.assertEqual(request.call_count, 1)
        self.assertFalse(self.part.exists())
        self.assertFalse(self.local.exists())
        self.assertFalse(self.out.exists())
        self.local.write_bytes(self.data)
        with patch('urllib.request.urlopen') as request:
            self.assertEqual(ASSETS.driver_archive(self.cache, self.out).read_bytes(), self.data)
        request.assert_not_called()
