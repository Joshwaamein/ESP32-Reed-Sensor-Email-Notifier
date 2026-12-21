"""Source contract: every alert uses one stable subject line."""

from pathlib import Path
import re
import unittest


class NotificationContract(unittest.TestCase):
    def test_all_alerts_use_the_original_subject(self):
        sketch = (
            Path(__file__).resolve().parents[1] / "brevo" / "sketch.ino"
        ).read_text()
        assignments = re.findall(r"\bmessage\.subject\s*=\s*([^;]+);", sketch)
        self.assertEqual(assignments, ['"Alert: Sensor Status Changed!"'])


if __name__ == "__main__":
    unittest.main(verbosity=2)