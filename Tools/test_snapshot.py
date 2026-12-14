"""Run the offline tool against generated clips in an isolated directory."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import wave

APP = Path(sys.argv.pop(1)).resolve()


class SnapshotTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.source = self.root / 'example.wav'
        with wave.open(str(self.source), 'wb') as audio:
            audio.setparams((2, 2, 48000, 0, 'NONE', ''))
            audio.writeframes(b'\x10\x00\x20\x00' * 1601)
        self.original = self.source.read_bytes()

    def run_tool(self, *args):
        return subprocess.run([str(APP), *args], cwd=self.root, capture_output=True, timeout=45)

    def test_input_cannot_be_replaced_by_a_png(self):
        result = self.run_tool(self.source, self.source)
        self.assertEqual(self.source.read_bytes(), self.original)
        self.assertNotEqual(result.returncode, 0)

    def test_existing_preview_survives(self):
        target = self.root / 'preview.png'
        target.write_bytes(b'previous preview')
        result = self.run_tool(target, self.source)
        self.assertEqual(target.read_bytes(), b'previous preview')
        self.assertNotEqual(result.returncode, 0)

    def test_bad_destination_returns_failure(self):
        result = self.run_tool(self.source / 'preview.png', self.source)
        self.assertNotEqual(result.returncode, 0)

    def test_frame_conflicts_are_found_before_writing(self):
        for name in ('audio.wav', 'f00000.png', 'f00001.png'):
            with self.subTest(name=name):
                folder = self.root / ('case-' + name)
                folder.mkdir()
                target = folder / name
                target.write_bytes(b'keep me')
                result = self.run_tool(folder, self.source, '--frames')
                self.assertEqual(target.read_bytes(), b'keep me')
                self.assertEqual(list(folder.iterdir()), [target])
                self.assertNotEqual(result.returncode, 0)

    def test_valid_frame_folder_keeps_the_partial_last_block(self):
        result = self.run_tool('frames', 'example.wav', '--frames')
        self.assertEqual(result.returncode, 0, result.stderr)
        folder = self.root / 'frames'
        self.assertEqual(sorted(p.name for p in folder.iterdir()),
                         ['audio.wav', 'f00000.png', 'f00001.png'])
        for image in folder.glob('*.png'):
            self.assertEqual(image.read_bytes()[:8], b'\x89PNG\r\n\x1a\n')
        with wave.open(str(folder / 'audio.wav'), 'rb') as output:
            self.assertEqual((output.getnchannels(), output.getsampwidth(), output.getframerate(),
                              output.getnframes()), (2, 3, 48000, 1601))
            self.assertEqual(len(output.readframes(1601)), 1601 * 6)
        self.assertEqual(self.source.read_bytes(), self.original)

    def test_invalid_options_do_not_produce_a_misleading_preview(self):
        for args in [('6',), ('missing.bin',), ('0', 'bad'), ('0', '0', '640'),
                     ('0', '0', '640', '0')]:
            with self.subTest(args=args):
                result = self.run_tool('invalid.png', 'example.wav', *args)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / 'invalid.png').exists())

    def test_single_image_and_incomplete_arguments(self):
        result = self.run_tool('single.png', 'example.wav')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / 'single.png').read_bytes()[:8], b'\x89PNG\r\n\x1a\n')
        self.assertNotEqual(self.run_tool('incomplete', '--frames').returncode, 0)


if __name__ == '__main__':
    unittest.main()
