"""Generate LAN-only Calendar Gift shortcuts. Signing is opt-in and uses Apple's macOS tool."""

import argparse
from pathlib import Path
import plistlib
import subprocess
from uuid import uuid4


DEFAULT_URL = "http://calendar-gift.local/v1/photo"
OUTPUT = Path(__file__).resolve().parents[1] / "shortcuts-build"


def uid():
    return str(uuid4()).upper()


def attachment(**value):
    return {"WFSerializationType": "WFTextTokenAttachment", "Value": value}


def text_field(value):
    if isinstance(value, str):
        content = {"string": value}
    else:
        content = {"string": "\ufffc", "attachmentsByRange": {"{0, 1}": value["Value"]}}
    return {"WFSerializationType": "WFTextTokenString", "Value": content}


def jpeg_headers():
    item = {"WFItemType": 0, "WFKey": text_field("Content-Type"), "WFValue": text_field("image/jpeg")}
    return {"WFSerializationType": "WFDictionaryFieldValue", "Value": {"WFDictionaryFieldValueItems": [item]}}


def album_filter():
    rules = [
        {"Property": "Album", "Operator": 4, "Values": {"String": "桌面相框", "Unit": 4}, "Removable": True},
        {"Property": "Media Type", "Operator": 5, "Values": {"Enumeration": {"Value": "Video"}, "Unit": 4},
         "Removable": True},
    ]
    return {
        "WFSerializationType": "WFContentPredicateTableTemplate",
        "Value": {"WFActionParameterFilterPrefix": 1, "WFActionParameterFilterTemplates": rules,
                  "WFContentPredicateBoundedDate": False},
    }


def workflow(random_photo):
    actions = []

    def action(identifier, name="", **params):
        params["UUID"] = uid()
        if name:
            params["CustomOutputName"] = name
        actions.append({"WFWorkflowActionIdentifier": "is.workflow.actions." + identifier,
                        "WFWorkflowActionParameters": params})
        return attachment(Type="ActionOutput", OutputUUID=params["UUID"], OutputName=name)

    def condition(value, code):
        group = uid()
        action("conditional", GroupingIdentifier=group, WFControlFlowMode=0, WFCondition=code,
               WFInput={"Type": "Variable", "Variable": value})
        return group

    if random_photo:
        photos = action("filter.photos", "相框相簿", WFContentItemFilter=album_filter())
        empty = condition(photos, 101)
        action("showresult", Text="请在「照片」中新建「桌面相框」相簿，加入照片后再试。")
        action("exit")
        action("conditional", GroupingIdentifier=empty, WFControlFlowMode=2)
        photo = action("getitemfromlist", "随机照片", WFInput=photos, WFItemSpecifier="Random Item")
    else:
        shared = attachment(Type="ExtensionInput")
        group = condition(shared, 100)
        action("getitemfromlist", "共享照片", WFInput=shared, WFItemSpecifier="First Item")
        action("conditional", GroupingIdentifier=group, WFControlFlowMode=1)
        action("selectphoto", "所选照片", WFSelectMultiplePhotos=False)
        photo = action("conditional", "待发送照片", GroupingIdentifier=group, WFControlFlowMode=2)

    resized = action("image.resize", "相框尺寸", WFImage=photo, WFImageResizeKey="Longest Edge",
                     WFImageResizeLength=800, WFImageResizeWidth=800)
    jpeg = action("image.convert", "相框照片", WFInput=resized, WFImageFormat="JPEG",
                  WFImageCompressionQuality=0.88, WFImagePreserveMetadata=False)
    response = action("downloadurl", "相框回复", WFURL=DEFAULT_URL, WFHTTPMethod="POST",
                      WFHTTPBodyType="File", WFRequestVariable=jpeg, WFHTTPHeaders=jpeg_headers())
    # Keep the HTTP response available to the notification without returning it to Photos.
    action("nothing")
    action("notification", WFNotificationActionBody=text_field(response),
           WFNotificationActionTitle="相框消息", WFNotificationActionSound=False)
    action("nothing")
    action("exit")
    return {
        "WFWorkflowClientVersion": "3036.0.4.2",
        "WFWorkflowMinimumClientVersion": 900,
        "WFWorkflowMinimumClientVersionString": "900",
        "WFWorkflowIcon": {"WFWorkflowIconGlyphNumber": 61459 if random_photo else 59682,
                           "WFWorkflowIconStartColor": 463140863 if random_photo else 946986495},
        "WFWorkflowTypes": [] if random_photo else ["ActionExtension"],
        "WFWorkflowInputContentItemClasses": [] if random_photo else ["WFImageContentItem"],
        "WFWorkflowHasShortcutInputVariables": not random_photo,
        "WFWorkflowHasOutputFallback": False,
        "WFWorkflowOutputContentItemClasses": [],
        "WFWorkflowImportQuestions": [],
        "WFWorkflowActions": actions,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sign", action="store_true", help="Send the generic templates to Apple for signing.")
    args = parser.parse_args()
    unsigned = OUTPUT / "unsigned"
    unsigned.mkdir(parents=True, exist_ok=True)
    for name, random_photo in [("发送到桌面相框", False), ("随机换一张", True)]:
        path = unsigned / f"{name}.shortcut"
        path.write_bytes(plistlib.dumps(workflow(random_photo), fmt=plistlib.FMT_BINARY))
        if args.sign:
            dest = OUTPUT / path.name
            subprocess.run(["shortcuts", "sign", "--mode", "anyone", "--input", path, "--output", dest], check=True)
            print(dest)
        else:
            print(path)


if __name__ == "__main__":
    main()
