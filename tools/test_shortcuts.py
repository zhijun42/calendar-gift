"""Check the unpaired templates without signing or accessing a photo library."""

import plistlib
import unittest

from tools.build_shortcuts import workflow


class FrameShortcutsTest(unittest.TestCase):
    def test_share_sheet_accepts_images(self):
        manual = workflow(False)
        self.assertIn("ActionExtension", manual["WFWorkflowTypes"])
        self.assertEqual(manual["WFWorkflowInputContentItemClasses"], ["WFImageContentItem"])
        self.assertIn("ExtensionInput", str(manual["WFWorkflowActions"]))

    def test_random_uses_dedicated_album(self):
        actions = workflow(True)["WFWorkflowActions"]
        filters = actions[0]["WFWorkflowActionParameters"]["WFContentItemFilter"]["Value"]
        album = next(rule for rule in filters["WFActionParameterFilterTemplates"] if rule["Property"] == "Album")
        self.assertEqual(album["Values"]["String"], "桌面相框")
        self.assertIn("Random Item", str(actions))

    def test_upload_and_notification(self):
        for random_photo in (False, True):
            with self.subTest(random_photo=random_photo):
                template = plistlib.loads(plistlib.dumps(workflow(random_photo), fmt=plistlib.FMT_BINARY))
                self.assertFalse(template["WFWorkflowImportQuestions"])
                self.assertNotIn("X-Frame-Key", str(template))
                actions = template["WFWorkflowActions"]
                names = [action["WFWorkflowActionIdentifier"].removeprefix("is.workflow.actions.") for action in actions]
                start = names.index("downloadurl")
                self.assertEqual(names[start:], ["downloadurl", "nothing", "notification", "nothing", "exit"])
                upload = actions[start]["WFWorkflowActionParameters"]
                self.assertEqual(upload["WFHTTPMethod"], "POST")
                self.assertEqual(upload["WFURL"], "http://calendar-gift.local/v1/photo")
                self.assertEqual(upload["WFHTTPBodyType"], "File")
                self.assertIn("image/jpeg", str(upload["WFHTTPHeaders"]))
                jpeg = actions[names.index("image.convert")]["WFWorkflowActionParameters"]
                self.assertFalse(jpeg["WFImagePreserveMetadata"])
                self.assertEqual(upload["WFRequestVariable"]["Value"]["OutputUUID"], jpeg["UUID"])
                notice = actions[names.index("notification")]["WFWorkflowActionParameters"]
                self.assertFalse(notice["WFNotificationActionSound"])
                self.assertIn(upload["UUID"], str(notice["WFNotificationActionBody"]))


if __name__ == "__main__":
    unittest.main()
