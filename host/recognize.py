"""Match a Switch screenshot against named local JPEG references."""
from io import BytesIO
import re

from PIL import Image, ImageChops


Region = tuple[int, int, int, int]
FULL = (1280, 720)
PREVIEW = (320, 180)


def _check_region(region: Region) -> Region:
    if (not isinstance(region, tuple) or len(region) != 4
            or not all(type(n) is int for n in region)
            or min(region[:2]) < 0 or min(region[2:]) <= 0):
        raise ValueError("Expected x,y,width,height with non-negative origin and positive size")
    return region


def parse_region(text: str) -> Region:
    if not isinstance(text, str) or not re.fullmatch(r"[0-9]+(?:,[0-9]+){3}", text):
        raise ValueError("Expected x,y,width,height in screenshot pixels")
    return _check_region(tuple(map(int, text.split(","))))


def _preview_region(region: Region | None):
    if region is None:
        return None
    x, y, w, h = region
    return x // 4, y // 4, (x + w + 3) // 4 - x // 4, (y + h + 3) // 4 - y // 4


def _preview_reference(jpeg):
    # Match device/preview_jpeg.cpp's reduced IDCT and quantization. Merely
    # resizing full RGB pixels makes narrow focus rings look too different.
    data = BytesIO()
    with Image.open(BytesIO(jpeg), formats=("JPEG",)) as image:
        image.draft("YCbCr", PREVIEW)
        image.save(data, "JPEG", quality=70, subsampling=2)
    return data.getvalue()


def _sample(jpeg: bytes, region: Region | None, size: tuple[int, int] | None, *, allow_preview=False):
    if not isinstance(jpeg, bytes):
        raise ValueError("Expected JPEG bytes")
    try:
        with Image.open(BytesIO(jpeg), formats=("JPEG",)) as image:
            original = image.size
            if allow_preview and size == FULL and original == PREVIEW:
                region = _preview_region(region)
            elif size is not None and size != original:
                raise ValueError("Screenshots and references must have the same dimensions")
            if region is not None:
                x, y, width, height = region
                if x + width > image.width or y + height > image.height:
                    raise ValueError("Region extends beyond the screenshot")
                sample = image.crop((x, y, x + width, y + height))
            else:
                # Decode full screens at a reduced JPEG scale. Regions use exact pixel bounds.
                if original != PREVIEW:
                    image.draft("RGB", (max(160, image.width // 4), max(90, image.height // 4)))
                sample = image
            if original == PREVIEW:
                # Suppress isolated chroma errors introduced by the second JPEG.
                grid = max(1, sample.width // 2), max(1, sample.height // 2)
                return original, sample.convert("RGB").resize(grid, Image.Resampling.BILINEAR)
            grid = min(160, sample.width), min(90, sample.height)
            return original, sample.convert("RGB").resize(grid, Image.Resampling.BOX)
    except (OSError, Image.DecompressionBombError) as exc:
        raise ValueError("Cannot decode JPEG") from exc


def _similarity(current: Image.Image, expected: Image.Image) -> float:
    # A focus change may affect only the outlines of two buttons. Measure the
    # worst 2% of tiles, using the largest RGB change per tile to retain hue.
    red, green, blue = ImageChops.difference(current, expected).split()
    histogram = ImageChops.lighter(red, ImageChops.lighter(green, blue)).histogram()
    count = (current.width * current.height + 49) // 50
    remaining, total = count, 0
    for difference in range(255, -1, -1):
        n = min(remaining, histogram[difference])
        total += n * difference
        remaining -= n
        if not remaining:
            break
    return 1 - total / (count * 255)


class Matcher:
    """Decode the reference set once for a sequence of frames."""

    def __init__(self, references: dict[str, bytes], region: Region | None = None,
                 threshold: float = 0.90):
        if not isinstance(references, dict) or not references:
            raise ValueError("At least one reference is required")
        if type(threshold) not in (int, float) or not 0 <= threshold <= 1:
            raise ValueError("Threshold must be between 0 and 1")
        self.threshold = threshold
        self.region = None if region is None else _check_region(region)
        self.size = None
        self.samples = {}
        self.preview_samples = None
        for label, jpeg in references.items():
            if not isinstance(label, str) or not label.strip():
                raise ValueError("Each reference needs a nonempty label")
            self.size, self.samples[label] = _sample(jpeg, self.region, self.size)
        self.references = references.copy() if self.size == FULL else {}

    def prepare_preview(self):
        if self.size == PREVIEW:
            return
        if self.size != FULL:
            raise ValueError("Preview references must be 1280x720 or 320x180")
        if self.preview_samples is None:
            region = _preview_region(self.region)
            self.preview_samples = {
                label: _sample(_preview_reference(source), region, PREVIEW)[1]
                for label, source in self.references.items()
            }
            self.references.clear()

    def match(self, jpeg: bytes) -> dict:
        size, current = _sample(jpeg, self.region, self.size, allow_preview=True)
        samples = self.samples
        if size != self.size:
            self.prepare_preview()
            samples = self.preview_samples
        scores = sorted(((_similarity(current, sample), label)
                         for label, sample in samples.items()), reverse=True)
        score, label = scores[0]
        if score < self.threshold:
            reason = "below_threshold"
        elif len(scores) > 1 and score - scores[1][0] < 0.02:
            reason = "ambiguous"
        else:
            reason = "matched"
        return {"label": label if reason == "matched" else None, "score": score, "reason": reason}


def match(jpeg: bytes, references: dict[str, bytes], region: Region | None = None,
          threshold: float = 0.90) -> dict:
    return Matcher(references, region, threshold).match(jpeg)
