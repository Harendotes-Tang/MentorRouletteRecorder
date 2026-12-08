#!/usr/bin/env python3
"""Validate (and optionally stamp) a MentorRecorder protocol profile.

No third-party dependencies. The checks mirror the checks the Collector performs in
src/Collector/Protocol/Profiles/ProfileLoader.cs, so a profile the Collector refuses is
refused here too. The converse does not hold everywhere: in the few places listed in the
README ("两份实现的已知差异") this tool is the stricter side and refuses a profile the
Collector would accept. A profile it cannot read or hash is reported as invalid; the
remaining paths on the command line are still checked.

Exit codes: 0 valid, 1 invalid, 2 could not run.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCHEMA_PATH = os.path.join(REPO, "protocol-profiles", "profile.schema.json")

REQUIRED_MESSAGE_FIELDS = {
    "CONTENT_FINDER_POP": ("roulette_id",),
    "ZONE_INITIALIZATION": (),
    "ZONE_TERRITORY": ("territory_id",),
    "DUTY_RESULT": ("outcome",),
    "PLAYER_JOB": ("job_id",),
    "ZONE_LEFT": (),
    "INSTANCE_LEFT": (),
    "MATCH_CANCELLED": (),
    # Nothing to require: on a build like CN 2026.09.15 the message announcing a match carries
    # no roulette id at any offset, and the message arriving is the whole observation.
    "MATCH_ANNOUNCED": (),
}

FIELD_SIZES = {"u8": 1, "u16": 2, "u32": 4, "i32": 4, "u64": 8}

# JsonSchemaValidator's "integer" is JsonElement.TryGetInt64: a signed 64-bit value.
INT64_MIN = -(2 ** 63)
INT64_MAX = 2 ** 63 - 1

# The longest hypothesis payload a guess may read from: Capture.ResearchPayloadPolicy.MaxPayloadBytes
# in the Collector (ProfileLoader checks guesses against it). Change both together.
RESEARCH_PAYLOAD_MAX = 512


# --------------------------------------------------------------------------- canonical JSON


def canonical(node) -> str:
    """Canonical JSON: sorted keys, no whitespace, integer numbers only.

    Deliberately narrow so that the Python writer and the C# writer cannot drift apart.
    """
    if node is None:
        return "null"
    if node is True:
        return "true"
    if node is False:
        return "false"
    if isinstance(node, int):
        return str(node)
    if isinstance(node, float):
        raise ValueError("a protocol profile may not contain a non-integer number")
    if isinstance(node, str):
        return canonical_string(node)
    if isinstance(node, list):
        return "[" + ",".join(canonical(item) for item in node) + "]"
    if isinstance(node, dict):
        parts = []
        for key in sorted(node.keys()):
            parts.append(canonical_string(key) + ":" + canonical(node[key]))
        return "{" + ",".join(parts) + "}"
    raise ValueError("unsupported JSON node: " + repr(type(node)))


_SHORT_ESCAPES = {
    chr(0x08): "\\b",
    chr(0x0C): "\\f",
    chr(0x0A): "\\n",
    chr(0x0D): "\\r",
    chr(0x09): "\\t",
    chr(0x22): "\\\"",
    chr(0x5C): "\\\\",
}


def canonical_string(text: str) -> str:
    out = ['"']
    for ch in text:
        if ch in _SHORT_ESCAPES:
            out.append(_SHORT_ESCAPES[ch])
        elif ord(ch) < 0x20:
            out.append("\\u%04x" % ord(ch))
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def profile_hash(document: dict) -> str:
    stripped = {k: v for k, v in document.items() if k != "profile_sha256"}
    return hashlib.sha256(canonical(stripped).encode("utf-8")).hexdigest()


# --------------------------------------------------------------------------- mini schema


def schema_errors(node, schema: dict, root: dict, path: str) -> list:
    errors = []
    if "$ref" in schema:
        ref = schema["$ref"]
        if not ref.startswith("#/"):
            return ["%s: unsupported $ref %s" % (path, ref)]
        target = root
        for segment in ref[2:].split("/"):
            target = target[segment]
        return schema_errors(node, target, root, path)

    if "enum" in schema and not any(_same_value(node, value) for value in schema["enum"]):
        errors.append("%s: value is not one of %s" % (path, schema["enum"]))
    if "const" in schema and not _same_value(node, schema["const"]):
        errors.append("%s: value must be %r" % (path, schema["const"]))

    types = schema.get("type")
    if types is not None:
        if isinstance(types, str):
            types = [types]
        if not any(_is_type(node, t) for t in types):
            errors.append("%s: expected type %s" % (path, "|".join(types)))
            return errors

    if isinstance(node, bool):
        return errors
    if isinstance(node, int):
        if "minimum" in schema and node < schema["minimum"]:
            errors.append("%s: below minimum %s" % (path, schema["minimum"]))
        if "maximum" in schema and node > schema["maximum"]:
            errors.append("%s: above maximum %s" % (path, schema["maximum"]))
    elif isinstance(node, str):
        # C#'s string.Length counts UTF-16 code units, so a character outside the BMP counts twice.
        length = len(node.encode("utf-16-le", "surrogatepass")) // 2
        if "minLength" in schema and length < schema["minLength"]:
            errors.append("%s: shorter than %s" % (path, schema["minLength"]))
        if "maxLength" in schema and length > schema["maxLength"]:
            errors.append("%s: longer than %s" % (path, schema["maxLength"]))
        if "pattern" in schema and re.search(schema["pattern"], node) is None:
            errors.append("%s: does not match %s" % (path, schema["pattern"]))
    elif isinstance(node, list):
        if "minItems" in schema and len(node) < schema["minItems"]:
            errors.append("%s: fewer than %s items" % (path, schema["minItems"]))
        if "maxItems" in schema and len(node) > schema["maxItems"]:
            errors.append("%s: more than %s items" % (path, schema["maxItems"]))
        if "items" in schema:
            for index, item in enumerate(node):
                errors += schema_errors(item, schema["items"], root, "%s[%d]" % (path, index))
    elif isinstance(node, dict):
        for key in schema.get("required", []):
            if key not in node:
                errors.append("%s: missing required property '%s'" % (path, key))
        properties = schema.get("properties", {})
        for key, value in node.items():
            if key in properties:
                errors += schema_errors(value, properties[key], root, "%s.%s" % (path, key))
            elif schema.get("additionalProperties", True) is False:
                errors.append("%s: unexpected property '%s'" % (path, key))
    return errors


def _same_value(node, expected) -> bool:
    """JSON equality as JsonSchemaValidator.SameValue reads it: the kinds must match first.

    Python's bool is an int (True == 1), so a plain == or `in` would let "size": true pass an
    enum of [1, 2] that the Collector refuses with E_PROFILE_SCHEMA.
    """
    if isinstance(node, bool) or isinstance(expected, bool):
        return isinstance(node, bool) and isinstance(expected, bool) and node == expected
    if isinstance(node, list) and isinstance(expected, list):
        return len(node) == len(expected) and all(map(_same_value, node, expected))
    if isinstance(node, dict) and isinstance(expected, dict):
        return node.keys() == expected.keys() and all(_same_value(node[k], expected[k]) for k in node)
    if isinstance(node, (list, dict)) or isinstance(expected, (list, dict)):
        return False
    return node == expected


def _is_type(node, name: str) -> bool:
    if name == "null":
        return node is None
    if name == "boolean":
        return isinstance(node, bool)
    if name == "integer":
        return (isinstance(node, int) and not isinstance(node, bool)
                and INT64_MIN <= node <= INT64_MAX)
    if name == "number":
        return isinstance(node, (int, float)) and not isinstance(node, bool)
    if name == "string":
        return isinstance(node, str)
    if name == "array":
        return isinstance(node, list)
    if name == "object":
        return isinstance(node, dict)
    return False


# --------------------------------------------------------------------------- semantics


def semantic_errors(document: dict, path: str) -> list:
    errors = []
    # The schema checks the spelling, not whether the day exists in the calendar.
    # Keep the accepted date range aligned with UtcTimestamp.TryParse in the Collector.
    try:
        datetime.datetime.strptime(document["generated_at"], "%Y-%m-%dT%H:%M:%S.%fZ")
    except ValueError:
        errors.append("generated_at is not a valid UTC timestamp")

    stem = os.path.splitext(os.path.basename(path))[0]
    if document.get("profile_id") != stem:
        errors.append("profile_id must equal the file name stem '%s'" % stem)

    directory = os.path.basename(os.path.dirname(os.path.abspath(path))).lower()
    region = document.get("region")
    expected_region = {"cn": "CN", "global": "GLOBAL", "tc": "TC", "synthetic": "UNKNOWN"}.get(directory)
    if expected_region is not None and region != expected_region:
        errors.append("region %r does not match directory '%s'" % (region, directory))

    status = document.get("compatibility_status")
    messages = document.get("messages") or []
    hypotheses = document.get("hypotheses") or []
    if "hypotheses" in document and status != "CANDIDATE":
        errors.append("only a CANDIDATE profile may declare hypotheses")
    hypothesis_names = [item["name"] for item in hypotheses]
    if len(hypothesis_names) != len(set(hypothesis_names)):
        errors.append("duplicate hypothesis name")
    identities = [(item["direction"], item["opcode"]) for item in hypotheses]
    if len(identities) != len(set(identities)):
        errors.append("duplicate hypothesis (direction, opcode) pair")
    guess_kinds = set()
    for hypothesis in hypotheses:
        errors += length_errors(hypothesis)
        for guess in hypothesis.get("guesses", []):
            if guess["kind"] in guess_kinds:
                errors.append("another hypothesis already guesses %s" % guess["kind"])
            guess_kinds.add(guess["kind"])
            length = hypothesis.get("expected_length")
            if length is None or length > RESEARCH_PAYLOAD_MAX or guess["offset"] + guess["size"] > length:
                errors.append("guess in %s needs an expected_length of at most %d and must lie inside it"
                              % (hypothesis["name"], RESEARCH_PAYLOAD_MAX))
    names = [message.get("name") for message in messages]
    if len(names) != len(set(names)):
        errors.append("duplicate message name")
    opcodes = [(message.get("direction"), message.get("opcode")) for message in messages]
    if len(opcodes) != len(set(opcodes)):
        errors.append("duplicate (direction, opcode) pair")

    if status == "UNSUPPORTED":
        if messages:
            errors.append("an UNSUPPORTED profile must not declare any message")
        if document.get("mentor_roulette_id") is not None:
            errors.append("an UNSUPPORTED profile must declare mentor_roulette_id: null")
    elif status == "CANDIDATE" and not messages and hypotheses:
        if document.get("mentor_roulette_id") is not None:
            errors.append("an opcode-only CANDIDATE profile must declare mentor_roulette_id: null")
    else:
        if document.get("mentor_roulette_id") is None:
            errors.append("a %s profile must declare a mentor_roulette_id" % status)
        # DUTY_RESULT is optional (docs/state-machine.md section 3.10): without it a duty
        # exit closes as UNKNOWN pending review instead of ever being inferred COMPLETED.
        for required in ("CONTENT_FINDER_POP", "ZONE_INITIALIZATION"):
            if required not in names:
                errors.append("missing required message %s" % required)

    if status == "SYNTHETIC" and directory != "synthetic":
        errors.append("a SYNTHETIC profile may only live in protocol-profiles/synthetic/")
    if status != "SYNTHETIC" and directory == "synthetic":
        errors.append("protocol-profiles/synthetic/ may only hold SYNTHETIC profiles")

    if status == "VERIFIED":
        covered = set()
        for item in document.get("provenance", {}).get("evidence", []):
            if item.get("method") != "SYNTHETIC":
                covered.add(item.get("field"))
        for message in messages:
            key = "messages.%s.opcode" % message["name"]
            if key not in covered:
                errors.append("VERIFIED profile lacks evidence for %s" % key)
        if "calibration" in document and "calibration.finder_request.roulette_field" not in covered:
            errors.append(
                "VERIFIED profile lacks evidence for calibration.finder_request.roulette_field")
        if ("finder_reply" in document.get("calibration", {})
                and "calibration.finder_reply.roulette_field" not in covered):
            errors.append(
                "VERIFIED profile lacks evidence for calibration.finder_reply.roulette_field")
    if "calibration" in document and status != "VERIFIED":
        errors.append("only a VERIFIED profile may carry a calibration template")
    if "calibration" in document:
        errors += calibration_errors(document["calibration"], messages)

    errors += announcement_errors(messages)

    for message in messages:
        if message["opcode"] in document.get("obfuscated_opcodes", []):
            errors.append("opcode %s is declared obfuscated and also declared as message %s" %
                          (message["opcode"], message["name"]))
        errors += message_errors(message)
    return errors


def announcement_errors(messages: list) -> list:
    """Where MATCH_ANNOUNCED may appear. Mirrors ProfileLoader.CheckAnnouncementContext.

    It exists for a build whose announcement carries no roulette id anywhere, where the profile
    already stands the player's own queue request in for the match and the announcement only adds
    the moment. Beside a CONTENT_FINDER_POP the server sends there is nothing for it to add, and a
    match is something the server tells the client.
    """
    announced = next((m for m in messages if m.get("name") == "MATCH_ANNOUNCED"), None)
    if announced is None:
        return []

    errors = []
    if announced.get("direction") != "SERVER_TO_CLIENT":
        errors.append("MATCH_ANNOUNCED must be SERVER_TO_CLIENT")
    pop = next((m for m in messages if m.get("name") == "CONTENT_FINDER_POP"), None)
    if pop is None or pop.get("direction") != "CLIENT_TO_SERVER":
        errors.append("MATCH_ANNOUNCED is only valid where CONTENT_FINDER_POP is CLIENT_TO_SERVER")
    return errors


def length_errors(message: dict) -> list:
    errors = []
    name = message.get("name")
    has_expected = "expected_length" in message
    has_range = "min_length" in message or "max_length" in message
    if has_expected == has_range:
        errors.append("%s: declare either expected_length or min_length/max_length" % name)
    if "min_length" in message and "max_length" in message:
        if message["max_length"] < message["min_length"]:
            errors.append("%s: max_length is below min_length" % name)
    return errors


def message_errors(message: dict) -> list:
    errors = length_errors(message)
    name = message.get("name")

    upper = message.get("expected_length", message.get("max_length"))
    field_names = [field["name"] for field in message.get("fields", [])]
    if len(field_names) != len(set(field_names)):
        errors.append("%s: duplicate field name" % name)
    for field in message.get("fields", []):
        size = FIELD_SIZES.get(field["type"])
        if size is None:
            if "length" not in field:
                errors.append("%s.%s: a bytes field requires a length" % (name, field["name"]))
                continue
            size = field["length"]
        elif "length" in field:
            errors.append("%s.%s: length applies to bytes fields only" % (name, field["name"]))
        if field["type"] == "bytes" and ("constraints" in field or "role" in field):
            # The parser skips a bytes field, so the filter or selector would never apply
            # (mirrors ProfileLoader.ReadFields, E_PROFILE_CONSTRAINT; audit 2026-11-20, D2-4).
            errors.append("%s.%s: a bytes field cannot carry constraints or a role" % (name, field["name"]))
        if upper is not None and field["offset"] + size > upper:
            errors.append("%s.%s: reads past the declared message length" % (name, field["name"]))
        constraints = field.get("constraints", {})
        if "min" in constraints and "max" in constraints:
            if constraints["max"] < constraints["min"]:
                errors.append("%s.%s: constraint max is below min" % (name, field["name"]))

    for required in REQUIRED_MESSAGE_FIELDS.get(name, ()):
        if required not in field_names:
            errors.append("%s: missing required field '%s'" % (name, required))
        elif any(field["name"] == required and field["type"] == "bytes"
                 for field in message.get("fields", [])):
            # No value is read out of a bytes field, so every message would be refused for lacking
            # it (mirrors ProfileLoader E_PROFILE_MISSING_FIELD; audit 2026-11-20, D2-4).
            errors.append("%s: required field '%s' must be an integer, not bytes" % (name, required))
    if name == "DUTY_RESULT" and not message.get("victory_values"):
        errors.append("DUTY_RESULT: victory_values must be a non-empty array")
    return errors


def calibration_errors(calibration: dict, messages: list) -> list:
    """Mirrors ProfileLoader.ReadCalibration: the roulette field must be a fixed-width
    integer (a bytes run has no numeric value to compare against an echoed roulette id) and
    must not read past the declared request length. ReadCalibration reads the field through
    ReadFields, so it also gets every other ordinary field check: no length on a fixed-width
    type, and no constraint max below its min.

    The optional finder_reply (ProfileLoader.ReadFinderReply) gets the same field checks plus
    three of its own: it must not describe CONTENT_FINDER_POP itself, the pop then declares no
    selector, and player_job needs a PLAYER_JOB of the reply's direction and exact length.

    The request's roulette field must be named roulette_id: the queue-inferred fallback
    (CalibratedShape.QueuePop) copies it as the one field of CONTENT_FINDER_POP, whose roulette_id
    the loader requires, so under any other name that fallback could never be written (audit
    2026-12-06, Q5-7).
    """
    request = calibration.get("finder_request", {})
    errors = roulette_field_errors("calibration.finder_request", request, "request")
    if request.get("roulette_field", {}).get("name") != "roulette_id":
        errors.append("calibration.finder_request.roulette_field: must be named roulette_id")
    if "finder_reply" in calibration:
        errors += finder_reply_errors(calibration["finder_reply"], messages)
    return errors


def roulette_field_errors(prefix: str, shape: dict, noun: str) -> list:
    errors = []
    field = shape.get("roulette_field", {})
    expected_length = shape.get("expected_length")
    field_type = field.get("type")
    if field_type != "bytes" and "length" in field:
        errors.append("%s.roulette_field: length applies to bytes fields only" % prefix)
    constraints = field.get("constraints", {})
    if "min" in constraints and "max" in constraints and constraints["max"] < constraints["min"]:
        errors.append("%s.roulette_field: constraint max is below min" % prefix)
    if field_type not in ("u8", "u16", "u32"):
        errors.append("%s.roulette_field: must be u8, u16 or u32" % prefix)
        return errors
    size = FIELD_SIZES[field_type]
    if expected_length is not None and field.get("offset", 0) + size > expected_length:
        errors.append("%s.roulette_field: reads past the declared %s length" % (prefix, noun))
    return errors


def finder_reply_errors(reply: dict, messages: list) -> list:
    errors = roulette_field_errors("calibration.finder_reply", reply, "reply")
    if errors:
        return errors
    by_name = {str(message.get("name")): message for message in messages}
    pop = by_name.get("CONTENT_FINDER_POP")
    field = reply.get("roulette_field", {})
    if pop is not None:
        pop_roulette = next((f for f in pop.get("fields", []) if f.get("name") == "roulette_id"), None)
        if (pop_roulette is not None and pop.get("direction") == reply.get("direction")
                and accepts_length(pop, reply.get("expected_length"))
                and pop_roulette.get("offset") == field.get("offset")
                and pop_roulette.get("type") == field.get("type")):
            errors.append("calibration.finder_reply: describes CONTENT_FINDER_POP itself; "
                          "omit it when the pop answers the request")
        if any(f.get("role") == "selector" for f in pop.get("fields", [])):
            errors.append("calibration.finder_reply: with a finder_reply, CONTENT_FINDER_POP is a "
                          "message of its own and must declare no selector")
    if reply.get("player_job") is True:
        job = by_name.get("PLAYER_JOB")
        if (job is None or job.get("direction") != reply.get("direction")
                or job.get("expected_length") != reply.get("expected_length")):
            errors.append("calibration.finder_reply.player_job: needs a PLAYER_JOB message of the "
                          "reply's direction and exact length")
    return errors


def accepts_length(message: dict, length) -> bool:
    """ProfileMessage.AcceptsLength: the exact length when declared, else the min/max range."""
    if length is None:
        return False
    if "expected_length" in message and message["expected_length"] is not None:
        return message["expected_length"] == length
    low = message.get("min_length")
    high = message.get("max_length")
    return (low is None or length >= low) and (high is None or length <= high)


def fixture_errors(document: dict, path: str) -> list:
    errors = []
    base = os.path.dirname(os.path.abspath(path))
    for entry in document.get("fixtures", []):
        if "\x00" in entry["path"]:
            # Path.GetFullPath throws on NUL, so ProfileLoader refuses the profile with
            # E_PROFILE_FIXTURE_PATH; os.path.isfile would only say "absent" (D2-5).
            errors.append("fixture %r: fixture path is invalid" % entry["path"])
            continue
        target = os.path.normpath(os.path.join(base, entry["path"]))
        if not os.path.isfile(target):
            continue
        try:
            with open(target, "rb") as handle:
                actual = hashlib.sha256(handle.read()).hexdigest()
        except OSError as error:
            errors.append("fixture %s: cannot read: %s" % (entry["path"], error))
            continue
        if actual != entry["sha256"]:
            errors.append("fixture %s: SHA-256 mismatch" % entry["path"])
    return errors


# --------------------------------------------------------------------------- entry point


def _reject_duplicate_keys(pairs: list) -> dict:
    """json.load would keep the last of two equal keys and hash the folded document, while
    CanonicalJson.cs writes every entry, so the Collector refuses what Python would accept
    (and --stamp would write a hash the Collector can never reproduce)."""
    document = {}
    for key, value in pairs:
        if key in document:
            raise ValueError("duplicate key %r" % key)
        document[key] = value
    return document


def validate(path: str, stamp: bool):
    try:
        with open(SCHEMA_PATH, "r", encoding="utf-8") as handle:
            schema = json.load(handle)
    except OSError as error:
        return 2, ["cannot read the schema: %s" % error]

    try:
        with open(path, "r", encoding="utf-8") as handle:
            document = json.load(handle, object_pairs_hook=_reject_duplicate_keys)
    except (OSError, ValueError) as error:
        return 1, ["cannot read the profile: %s" % error]

    errors = schema_errors(document, schema, schema, "$")
    if errors:
        return 1, errors

    try:
        expected = profile_hash(document)
    except ValueError as error:
        # A string UTF-8 cannot encode (a lone surrogate escape such as "\ud800") or a number
        # the canonical form refuses: no hash can be computed or stamped, and the Collector
        # cannot read such a string either. Refused before --stamp writes anything.
        return 1, ["cannot compute the canonical hash: %s" % error]

    if stamp:
        document["profile_sha256"] = expected
        try:
            with open(path, "w", encoding="utf-8", newline="\n") as handle:
                json.dump(document, handle, ensure_ascii=False, indent=2)
                handle.write("\n")
        except OSError as error:
            return 2, ["cannot write the stamped profile: %s" % error]

    if document["profile_sha256"] != expected:
        errors.append("profile_sha256 mismatch: expected %s" % expected)
    errors += semantic_errors(document, path)
    errors += fixture_errors(document, path)
    return (1 if errors else 0), errors


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="+", help="profile JSON files to check")
    parser.add_argument("--stamp", action="store_true",
                        help="recompute and write profile_sha256 before checking")
    args = parser.parse_args(argv)

    worst = 0
    for path in args.paths:
        code, errors = validate(path, args.stamp)
        worst = max(worst, code)
        label = "OK" if code == 0 else "FAILED"
        print("%s: %s" % (path, label))
        for error in errors:
            print("  - %s" % error)
    return worst


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
