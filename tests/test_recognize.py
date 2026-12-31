"""Generated fixtures keep private references off disk."""
from importlib.util import find_spec
from io import BytesIO
import unittest

if find_spec("PIL"):
    from PIL import Image, ImageDraw
    from host.recognize import Matcher, match, parse_region


def frame(button=0, banner="#333333", size=(1280, 720), quality=90):
    image = Image.new("RGB", size, "#181818")
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 1279, 191), fill=banner)
    x = 360 + button * 200
    draw.rectangle((x, 440, x + 175, 495), fill="#302133", outline="#1483f2", width=3)
    data = BytesIO()
    image.save(data, format="JPEG", quality=quality)
    return data.getvalue()


@unittest.skipUnless(find_spec("PIL"), "requires Pillow")
class TestRecognize(unittest.TestCase):
    def test_focus_changes_on_similar_background(self):
        left, right = frame(), frame(2)
        result = match(right, {"cancel": left})
        self.assertIsNone(result["label"])
        self.assertEqual(result["reason"], "below_threshold")
        matcher = Matcher({"cancel": left, "exit": right})
        self.assertEqual(matcher.match(frame(quality=80))["label"], "cancel")
        self.assertEqual(matcher.match(frame(2, quality=85))["label"], "exit")
        self.assertIsNone(matcher.match(frame(1))["label"])

    def test_region_excludes_animation(self):
        references = {"cancel": frame(), "exit": frame(2)}
        changed = frame(2, "#999999")
        self.assertIsNone(match(changed, references)["label"])
        region = parse_region("340,432,640,80")
        self.assertEqual(match(changed, references, region)["label"], "exit")
        # A crop which misses both buttons is ambiguous, even with a perfect score.
        self.assertEqual(match(frame(), references, (0, 0, 120, 60)),
                         {"label": None, "score": 1.0, "reason": "ambiguous"})

    def test_threshold_and_close_scores(self):
        base = frame()
        close = frame(banner="#353535")
        self.assertIsNone(match(base, {"first": base, "second": close})["label"])
        self.assertEqual(match(close, {"first": base})["label"], "first")
        self.assertIsNone(match(close, {"first": base}, threshold=1)["label"])

    def test_preview_matches_full_size_reference_with_original_coordinates(self):
        references = {"cancel": frame(), "exit": frame(2)}
        matcher = Matcher(references, (341, 433, 639, 79))
        for label, jpeg in references.items():
            with Image.open(BytesIO(jpeg)) as image:
                data = BytesIO()
                image.resize((320, 180), Image.Resampling.BOX).save(data, "JPEG", quality=70)
                self.assertEqual(matcher.match(data.getvalue())["label"], label)
                self.assertEqual(matcher.match(jpeg)["label"], label)
        for size in ((320, 181), (1280, 180), (640, 360)):
            with self.assertRaises(ValueError):
                matcher.match(frame(size=size))
        with self.assertRaises(ValueError):
            Matcher({"first": references["cancel"], "second": frame(size=(320, 180))})

    def test_validation_precedes_use(self):
        for text in ["", "0,0,20", "0,0,0,9", "0,-2,4,5", "0,0,4,5,6", "0,0,2,1.5"]:
            with self.subTest(text=text), self.assertRaises(ValueError):
                parse_region(text)
        base, small = frame(), frame(size=(640, 360))
        for refs in [{}, {"": base}, {"bad": b"not jpeg"}, {"bad": base[:-80]},
                     {"one": base, "two": small}]:
            with self.assertRaises(ValueError):
                Matcher(refs)
        for region in [(1270, 0, 11, 10), (0, 720, 1, 1), (0, 0, -1, 9), (False, 0, 2, 9)]:
            with self.assertRaises(ValueError):
                Matcher({"ok": base}, region)
        for threshold in [float("nan"), -1, 1.1, True]:
            with self.assertRaises(ValueError):
                Matcher({"ok": base}, threshold=threshold)
        matcher = Matcher({"ok": base})
        for jpeg in [small, b"invalid", base[:80]]:
            with self.assertRaises(ValueError):
                matcher.match(jpeg)
