from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]

class BuildSourceManifestTest(unittest.TestCase):
    def test_powershell_stages_all_module_sources_and_local_includes(self):
        script = (ROOT / 'build-smoothaf.ps1').read_text(encoding='utf8')
        block = script.split('$sourceFiles = @(', 1)[1].split('\n        )', 1)[0]
        staged = set(re.findall(r"'([^']+\.(?:c|h))'", block))
        makefile = (ROOT / 'integration/Makefile').read_text(encoding='utf8')
        objects = re.search(r'^MODULE_OBJS=(.*)$', makefile, re.M).group(1).split()
        pending = [x.removesuffix('.o') + '.c' for x in objects]
        needed = set()
        while pending:
            name = pending.pop()
            if name in needed: continue
            needed.add(name)
            path = ROOT / 'src' / name
            self.assertTrue(path.is_file(), name)
            for include in re.findall(r'^\s*#\s*include\s+"(smoothaf_[^"]+\.h)"', path.read_text(encoding='utf8'), re.M):
                pending.append(include)
        self.assertEqual(set(), needed - staged, f'Missing from build staging: {sorted(needed-staged)}')

    def test_shell_stages_all_sources(self):
        script = (ROOT / 'build-3a.sh').read_text(encoding='utf8')
        self.assertIn('cp /src/src/*.c /src/src/*.h "$integration/"', script)

if __name__ == '__main__':
    unittest.main()
