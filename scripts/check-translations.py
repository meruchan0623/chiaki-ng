#!/usr/bin/env python3
"""Validate bundled Chinese catalogs without requiring Qt or an Android SDK."""
import json
import re
import sys
from collections import Counter
from pathlib import Path
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
errors = []


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            errors.append(f"Duplicate JSON key: {key!r}")
        result[key] = value
    return result


def placeholders(text):
    return Counter(re.findall(r"%(?:L?\d+|n|(?:\d+\$)?[sdif])", text))


catalog = {}
for path in sorted((ROOT / "gui/translations").glob("zh_CN_*.json")):
    entries = json.loads(path.read_text(), object_pairs_hook=unique_object)
    for source, translation in entries.items():
        if not isinstance(translation, str) or not translation:
            errors.append(f"{path.name}: empty translation for {source!r}")
            continue
        if source in catalog and catalog[source] != translation:
            errors.append(f"{path.name}: conflicting translation for {source!r}")
        catalog[source] = translation
        if placeholders(source) != placeholders(translation):
            errors.append(f"{path.name}: placeholder mismatch for {source!r}")
        tags = lambda s: Counter(re.findall(r"</?[A-Za-z][^>]*>", s))
        if tags(source) != tags(translation):
            errors.append(f"{path.name}: HTML mismatch for {source!r}")
        if source.count('\n') != translation.count('\n'):
            errors.append(f"{path.name}: newline mismatch for {source!r}")

# Static qsTr()/tr() and explicitly contextualized C++ translations.
string = r'"(?:[^"\\]|\\.)*"'
static_call = re.compile(r'\b(?:qsTr|tr)\(\s*((?:' + string + r'\s*)+)')
context_call = re.compile(r'QCoreApplication::translate\(\s*' + string + r'\s*,\s*((?:' + string + r'\s*)+)')
sources = set()
for path in list((ROOT / "gui/src").rglob("*.qml")) + list((ROOT / "gui/src").glob("*.cpp")) + list((ROOT / "gui/include").glob("*.h")):
    content = path.read_text()
    for pattern in (static_call, context_call):
        for match in pattern.finditer(content):
            source = ''.join(json.loads(s) for s in re.findall(string, match[1]))
            if source:
                sources.add(source)
                if source not in catalog:
                    errors.append(f"{path.relative_to(ROOT)}: missing {source!r}")

# These functions return stable English identifiers translated at the UI boundary.
for filename, function in [("lib/src/common.c", "chiaki_error_string"),
                           ("lib/src/session.c", "chiaki_quit_reason_string"),
                           ("lib/src/discovery.c", "chiaki_discovery_host_state_string"),
                           ("gui/src/settings.cpp", "ControllerButtonSourceName")]:
    content = (ROOT / filename).read_text().split(function + '(', 1)[1].split('\n}', 1)[0]
    for literal in re.findall(r'\breturn\s+(' + string + r')\s*;', content):
        if json.loads(literal) not in catalog:
            errors.append(f"{filename}: missing dynamic UI message {literal}")

resource_dir = ROOT / "android/app/src/main/res"
read_strings = lambda path: {e.attrib['name']: ''.join(e.itertext()) for e in ET.parse(path).getroot() if e.tag == 'string'}
english = read_strings(resource_dir / 'values/strings.xml')
chinese = read_strings(resource_dir / 'values-zh-rCN/strings.xml')
if english.keys() != chinese.keys():
    errors.append(f"Android resource keys differ: {english.keys() ^ chinese.keys()}")
for key in english.keys() & chinese.keys():
    if placeholders(english[key]) != placeholders(chinese[key]):
        errors.append(f"Android placeholder mismatch: {key}")
    if key.startswith('preferences_') and key.endswith('_key') and english[key] != chinese[key]:
        errors.append(f"Android preference key translated: {key}")

if errors:
    print('\n'.join(errors), file=sys.stderr)
    sys.exit(1)
print(f"PASS: {len(catalog)} desktop translations; {len(sources)} static UI strings covered; {len(chinese)} Android resources; placeholders, HTML, newlines and native messages checked.")
