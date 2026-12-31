"""Exercise the real release-preparation CLI and the candidate's pending notes."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/release_notes.py"
NOTE = "RELEASE_NOTE.md"
DIRECTORY = "release-notes"
ORIGINAL = ("# GraphicsEngine Release Note\n\n## Unreleased\n\n"
            "- Legacy change.\n\n## v1.0.0 (2026-01-01)\n\n- Historical change.\n").encode()
FIRST = "101-first-111111111111.md"
LAST = "102-last-222222222222.md"
FIRST_DATA = "- First change: 1 μm.\n- Second bullet.\n".encode()
LAST_DATA = b"- Last change.\n"
COMBINED = ORIGINAL.replace(b"## Unreleased\n", b"## Unreleased\n\n" + FIRST_DATA + LAST_DATA, 1)


class ReleaseNoteTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / DIRECTORY).mkdir()
        self.write(NOTE, ORIGINAL)
        self.write(f"{DIRECTORY}/README.md", b"# Pending release notes\n")
        self.git("init", "-q")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "user.name", "Release Notes Test")
        self.git("config", "core.autocrlf", "false")
        self.commit("initial")

    def write(self, path: str, data: bytes) -> None:
        (self.root / path).write_bytes(data)

    def fragment(self, name, data):
        self.write(f"{DIRECTORY}/{name}", data)

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True, capture_output=True).stdout

    def commit(self, message):
        self.git("add", ".")
        self.git("commit", "-qm", message)
        return self.git("rev-parse", "HEAD").decode().strip()

    def cli(self, *args, success=True):
        result = subprocess.run([sys.executable, "-B", str(TOOL), "--root", str(self.root), *args],
                                cwd=self.root, capture_output=True)
        self.assertEqual(result.returncode, 0 if success else 1, result.stderr.decode(errors="replace"))
        return result

    def snapshot(self):
        files = (self.root / DIRECTORY).iterdir()
        return ((self.root / NOTE).read_bytes(),
                [(p.name, p.read_bytes()) for p in sorted(files) if p.is_file() and not p.is_symlink()],
                self.git("status", "--porcelain=v1", "--untracked-files=all"))

    def test_candidate_pending_fragments(self):
        # Existing full candidate Python lane discovers this test; it reads only.
        result = subprocess.run([sys.executable, "-B", str(TOOL), "check"], cwd=ROOT, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def test_preview_deterministic_read_only_and_history_unchanged(self):
        self.fragment(LAST, LAST_DATA)
        self.fragment(FIRST, FIRST_DATA)
        before = self.snapshot()
        self.assertIn(b"2 release-note fragment(s)", self.cli().stdout)
        self.assertEqual(self.cli("preview").stdout, COMBINED)
        self.assertEqual(self.cli("preview").stdout, COMBINED)
        self.assertEqual(self.snapshot(), before)

    def test_collect_consumes_only_fragments_and_repeat_is_noop(self):
        self.fragment(LAST, LAST_DATA)
        self.fragment(FIRST, FIRST_DATA)
        original_head = self.commit("pending fragments")
        self.write("unrelated.txt", b"not part of the release\n")
        self.assertIn(b"Collected 2", self.cli("collect").stdout)
        self.assertEqual((self.root / NOTE).read_bytes(), COMBINED)
        self.assertFalse((self.root / DIRECTORY / FIRST).exists())
        self.assertFalse((self.root / DIRECTORY / LAST).exists())
        self.assertEqual((self.root / DIRECTORY / "README.md").read_bytes(), b"# Pending release notes\n")
        self.assertEqual((self.root / "unrelated.txt").read_bytes(), b"not part of the release\n")
        self.assertEqual(self.git("rev-parse", "HEAD").decode().strip(), original_head)
        self.assertEqual(self.git("tag", "--list"), b"")
        self.assertEqual(self.git("diff", "--cached", "--name-status").splitlines(), [
            b"M\tRELEASE_NOTE.md", f"D\t{DIRECTORY}/{FIRST}".encode(), f"D\t{DIRECTORY}/{LAST}".encode()])
        before = self.snapshot()
        self.assertIn(b"No pending", self.cli("collect").stdout)
        self.assertEqual(self.cli("preview").stdout, COMBINED)
        self.assertEqual(self.snapshot(), before)

    def test_clean_empty_collection_is_noop(self):
        before = self.snapshot()
        self.assertEqual(self.cli("preview").stdout, ORIGINAL)
        self.assertIn(b"No pending", self.cli("collect").stdout)
        self.assertEqual(self.snapshot(), before)

    def test_untracked_modified_and_staged_inputs_refuse_without_writes(self):
        self.fragment(FIRST, FIRST_DATA)
        before = self.snapshot()
        self.assertIn(b"commit or restore", self.cli("collect", success=False).stderr)
        self.assertEqual(self.snapshot(), before)
        self.commit("first")
        self.write(NOTE, ORIGINAL.replace(b"Legacy change", b"Changed legacy"))
        before = self.snapshot()
        self.assertIn(b"commit or restore", self.cli("collect", success=False).stderr)
        self.assertEqual(self.snapshot(), before)
        self.git("add", NOTE)
        before = self.snapshot()
        self.assertIn(b"commit or restore", self.cli("collect", success=False).stderr)
        self.assertEqual(self.snapshot(), before)

    def test_missing_fragments_are_not_a_successful_empty_collection(self):
        self.fragment(FIRST, FIRST_DATA)
        self.commit("pending fragment")
        (self.root / DIRECTORY / FIRST).unlink()
        before = self.snapshot()
        self.assertIn(b"checkout and index fragments differ", self.cli("collect", success=False).stderr)
        self.assertEqual(self.snapshot(), before)
        self.git("add", "-u", DIRECTORY)
        before = self.snapshot()
        self.assertIn(b"without staging their complete collection", self.cli("collect", success=False).stderr)
        self.assertEqual(self.snapshot(), before)
        self.git("restore", "--source=HEAD", "--staged", "--worktree", DIRECTORY)
        self.cli("collect")
        self.cli("collect")

    def test_duplicate_between_fragments_or_legacy_refuses_without_writes(self):
        cases = (b"- Legacy change.\n", FIRST_DATA, "- First change: 1 μm.\n".encode())
        self.fragment(FIRST, FIRST_DATA)
        for duplicate in cases:
            with self.subTest(duplicate=duplicate):
                self.fragment(LAST, duplicate)
                before = self.snapshot()
                self.assertIn(b"duplicate bullet", self.cli("check", success=False).stderr)
                self.assertIn(b"duplicate bullet", self.cli("collect", success=False).stderr)
                self.assertEqual(self.snapshot(), before)
        self.fragment(LAST, b"- Historical change.\n")
        self.cli("check")  # earlier released duplicates are not current duplicates
        self.fragment(FIRST, "- Caf\u00e9.\n".encode())
        self.fragment(LAST, "- Cafe\u0301.\n".encode())
        self.assertIn(b"duplicate bullet", self.cli("check", success=False).stderr)

    def test_invalid_inputs_are_not_collected(self):
        invalid = [b"", b"\n", b"- \n", b"Bullet without list marker\n", b"- Missing newline",
                   b"- Bad UTF-8 \xff\n", b"\xef\xbb\xbf- BOM\n", b"- NUL\0\n", b"- Trailing space \n",
                   b"- First\r\n- Second\n", b"- Relative [link](../docs/thing.md)\n",
                   b"- <!-- hidden -->\n", b"<<<<<<< HEAD\n- One.\n=======\n- Two.\n>>>>>>> branch\n"]
        for data in invalid:
            with self.subTest(data=data):
                self.fragment(FIRST, data)
                before = self.snapshot()
                self.cli("check", success=False)
                self.cli("preview", success=False)
                self.cli("collect", success=False)
                self.assertEqual(self.snapshot(), before)
        (self.root / DIRECTORY / FIRST).unlink()
        self.fragment("invalid-name.md", FIRST_DATA)
        self.assertIn(b"12-hex-id", self.cli("check", success=False).stderr)
        (self.root / DIRECTORY / "invalid-name.md").unlink()
        (self.root / DIRECTORY / "unexpected").mkdir()
        self.assertIn(b"regular file", self.cli("check", success=False).stderr)

    @unittest.skipIf(os.name == "nt", "symlink fixture needs local symlink privilege on Windows")
    def test_symlink_refused(self):
        (self.root / DIRECTORY / FIRST).symlink_to(self.root / NOTE)
        self.assertIn(b"regular file", self.cli("check", success=False).stderr)

    def test_bad_unreleased_heading_refused(self):
        for data in (ORIGINAL.replace(b"## Unreleased", b"## Future"),
                     ORIGINAL + b"\n## Unreleased\n", b"## v0.1.0\n\n" + ORIGINAL,
                     ORIGINAL.replace(b"- Legacy change.", b"<<<<<<< HEAD")):
            self.write(NOTE, data)
            before = self.snapshot()
            self.cli("preview", success=False)
            self.cli("collect", success=False)
            self.assertEqual(self.snapshot(), before)

    def test_new_creates_unique_files_with_same_slug_and_checks_format(self):
        first = self.cli("new", "379-change", "First change.").stdout.decode().strip()
        last = self.cli("new", "379-change", "Second change.").stdout.decode().strip()
        self.assertNotEqual(first, last)
        for path in (first, last):
            self.assertRegex(path, r"^release-notes/379-change-[0-9a-f]{12}\.md$")
            self.assertTrue((self.root / path).is_file())
        before = self.snapshot()
        self.cli("new", "379-change", "First change.", success=False)
        self.cli("new", "../escape", "Not allowed.", success=False)
        self.cli("new", "379-change", "First line.\n- Injected bullet.", success=False)
        self.assertEqual(self.snapshot(), before)

    def test_crlf_checkout_collection(self):
        self.git("config", "core.autocrlf", "true")
        self.fragment(FIRST, FIRST_DATA)
        self.commit("CRLF checkout fixture")
        # Recreate only our fixture inputs from the index with checkout conversion.
        for path in (NOTE, f"{DIRECTORY}/{FIRST}"):
            (self.root / path).unlink()
            self.git("checkout", "--", path)
        self.assertIn(b"\r\n", (self.root / NOTE).read_bytes())
        self.assertIn(b"\r\n", self.cli("preview").stdout)
        self.cli("collect")
        self.assertEqual(self.git("show", f":{NOTE}"), ORIGINAL.replace(b"## Unreleased\n", b"## Unreleased\n\n" + FIRST_DATA, 1))
        self.assertFalse((self.root / DIRECTORY / FIRST).exists())
        self.cli("collect")

    def test_independent_branch_additions_merge_without_shared_file_conflict(self):
        base = self.git("rev-parse", "HEAD").decode().strip()
        self.git("checkout", "-qb", "first", base)
        self.fragment(FIRST, FIRST_DATA)
        first = self.commit("first PR")
        self.git("checkout", "-qb", "last", base)
        self.fragment(LAST, LAST_DATA)
        last = self.commit("second PR")
        tree = self.git("merge-tree", "--write-tree", first, last).decode().strip()
        self.assertRegex(tree, r"^[0-9a-f]{40}$")
        merged = self.git("commit-tree", tree, "-p", first, "-p", last, "-m", "Test merge").decode().strip()
        self.git("checkout", "-q", "--detach", merged)
        self.assertEqual((self.root / NOTE).read_bytes(), ORIGINAL)
        self.assertEqual(self.cli("preview").stdout, COMBINED)
        self.cli("collect")
        self.assertEqual((self.root / NOTE).read_bytes(), COMBINED)


if __name__ == "__main__":
    unittest.main()
