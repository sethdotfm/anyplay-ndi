"""No NDI SDK file, library or other binary is in the repository."""

import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent


class NoSdk(unittest.TestCase):
    def test_repository_holds_no_sdk_file_and_no_binary(self):
        listed = subprocess.run(
            ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
            cwd=ROOT, check=True, capture_output=True,
        ).stdout.decode()
        names = [n for n in listed.split("\0") if n and (ROOT / n).is_file()]
        self.assertIn("LICENSE", names)
        for name in names:
            base = name.rsplit("/", 1)[-1].lower()
            self.assertFalse(base.startswith("processing.ndi") or "libndi" in base, name)
            self.assertNotIn(b"\0", (ROOT / name).read_bytes(), f"{name} is binary")

    def test_only_the_runtime_layer_includes_the_sdk(self):
        users = [p.name for p in (ROOT / "src").iterdir() if "Processing.NDI" in p.read_text("utf-8")]
        self.assertEqual(users, ["runtime_ndi.cpp"])


if __name__ == "__main__":
    unittest.main()
