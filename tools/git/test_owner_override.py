"""Unit tests for owner identity and exact-request validation; no network."""

import subprocess
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
import owner_override as override

REPO = "Minu-Park/Fixture"
HEAD = "a" * 40
OWNER = {"login": "Minu-Park", "id": 139185865, "type": "User"}
REASON = "Owner requests skipping two evidence gates"


class OwnerOverrideTests(unittest.TestCase):
    def setUp(self):
        self.repository = {"full_name": REPO, "owner": dict(OWNER), "default_branch": "main"}
        self.pr = {"base": {"repo": self.repository, "ref": "main"},
                   "head": {"repo": self.repository, "ref": "topic", "sha": HEAD}}

    def test_authentication_requires_the_verified_repository_owner(self):
        request = override.request(57, HEAD, REASON)
        override.verify(OWNER, self.repository, REPO, self.pr, request)
        with self.assertRaisesRegex(override.OverrideRefused, "authenticated repository owner"):
            override.verify({**OWNER, "id": 2}, self.repository, REPO, self.pr, request)
        with self.assertRaisesRegex(override.OverrideRefused, "canonical main"):
            override.verify(OWNER, {**self.repository, "owner": {**OWNER, "id": 2}}, REPO, self.pr, request)

    def test_full_exact_head_and_single_line_reason_required(self):
        for head, reason in ((HEAD[:12], REASON), (HEAD, None), (HEAD, ""),
                             (HEAD, "a\nb"), (HEAD, "a" * 141)):
            with self.subTest(head=head, reason=reason), self.assertRaises(override.OverrideRefused):
                override.request(57, head, reason)
        self.assertEqual(override.request(57, HEAD, "  오너 승인  ").reason, "오너 승인")

    def test_canonical_main_same_repo_and_exact_head_required(self):
        request = override.request(57, HEAD, REASON)
        for edit, fields in (("base", {"ref": "other"}), ("head", {"repo": {"full_name": "Other/Fixture"}}),
                             ("head", {"sha": "b" * 40})):
            pr = {**self.pr, edit: {**self.pr[edit], **fields}}
            with self.subTest(fields=fields), self.assertRaises(override.OverrideRefused):
                override.verify(OWNER, self.repository, REPO, pr, request)

    def test_audit_does_not_publish_freeform_reason(self):
        audit = override.audit(HEAD)
        self.assertIn("hosted CI success evidence and review verdict", audit)
        self.assertIn("All other merge gates apply", audit)
        self.assertNotIn(REASON, audit)

    def test_opt_in_cli_requires_exact_head_and_reason(self):
        cli = Path(__file__).with_name("merge_pr.py")
        for args in (["--owner-override"], ["--reason", REASON],
                     ["--owner-override", "--reason", REASON, "--expect-head", HEAD, "--preview-docs"]):
            with self.subTest(args=args):
                p = subprocess.run([sys.executable, "-B", str(cli), "57", *args],
                                   capture_output=True, text=True, encoding="utf-8", check=False)
                self.assertEqual(p.returncode, 2, p.stderr)
                self.assertRegex(p.stderr, r"\brequire(?:s)?\b")


if __name__ == "__main__":
    unittest.main()
