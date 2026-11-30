"""Offline SSL context lifecycle must not imply a working network connection."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class OfflineSslContextTest(unittest.TestCase):
    def test_context_lifecycle_succeeds_but_connections_fail(self):
        source = (ROOT / 'nxnative/dm/host/hle_net.c').read_text()
        self.assertIn('#include "hle.h"', source)
        # Compile the actual hooks with only the registration layer stubbed out.
        # Result constants are taken from the production header.
        header = (ROOT / 'nxnative/dm/host/hle.h').read_text()
        constants = '\n'.join(next(line for line in header.splitlines()
                                   if line.startswith('#define ' + name + ' '))
                              for name in ('RES_OK', 'RES_FAIL'))
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef uint32_t Result;
#define HLE_FORCE(mangled, why, ret, cname, ...) ret cname(__VA_ARGS__)
''' + constants + '\n' + source.replace('#include "hle.h"', '', 1) + r'''
int main(void) {
    uint64_t context = 0, connection = 0, pki = 0;
    uint32_t error = 0;
    char data[4] = {0};
    assert(h_ssl_InitCpp() == RES_OK);
    assert(h_ssl_CtxCreate(&context, 1) == RES_OK);
    assert(h_ssl_CtxRegPki(&context, &pki, 0) == RES_FAIL);
    assert(h_ssl_CnCreate(&connection, &context) == RES_FAIL);
    assert(h_ssl_CnHandshake(&connection) == RES_FAIL);
    assert(h_ssl_CnVerifyErr(&connection, &error) == RES_FAIL);
    assert(h_ssl_CnRead(&connection, data, sizeof data) == -1);
    assert(h_ssl_CnWrite(&connection, data, sizeof data) == -1);
    assert(h_ssl_CtxDestroy(&context) == RES_OK);
    assert(h_ssl_CtxCreate(&context, 1) == RES_OK);
    assert(h_ssl_CtxDestroy(&context) == RES_OK);
    assert(h_ssl_FinCpp() == RES_OK);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'ssl.c').write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(path / 'ssl.c'), '-o', str(path / 'ssl')], check=True)
            subprocess.run([str(path / 'ssl')], check=True, cwd=directory)


if __name__ == '__main__':
    unittest.main()
