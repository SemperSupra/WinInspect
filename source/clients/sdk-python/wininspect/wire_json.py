"""Strict, bounded JSON decoding for WinInspect wire responses."""
import json
import math

MAX_JSON_BYTES = 10 * 1024 * 1024
MAX_JSON_DEPTH = 256


def _pairs(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError("Duplicate JSON member")
        obj[key] = value
    return obj


def _constant(_):
    raise ValueError("Non-JSON number")


def _float(raw):
    value = float(raw)
    if not math.isfinite(value):
        raise ValueError("Non-finite number")
    if value == 0 and any(c in '123456789' for c in raw.lower().split('e', 1)[0]):
        raise ValueError("Number underflows representable range")
    return value


def _integer(raw):
    value = int(raw)
    if not math.isfinite(float(value)):
        raise ValueError("Non-finite number")
    return value


def strict_loads(payload):
    """Reject ambiguous keys, malformed Unicode, non-finite numbers and deep input.

    JSON member names are compared after decoding escapes. Check container depth
    before recursive decoding, then validate decoded scalar strings. Errors never
    include the untrusted payload. This does not establish peer identity.
    """
    try:
        if not isinstance(payload, (str, bytes)) or len(payload) > MAX_JSON_BYTES:
            raise ValueError("Invalid JSON input")
        if isinstance(payload, bytes):
            text = payload.decode('utf-8', errors='strict')
        else:
            if len(payload.encode('utf-8', errors='strict')) > MAX_JSON_BYTES:
                raise ValueError("JSON size limit")
            text = payload
        depth = 0
        quoted = False
        escaped = False
        for ch in text:
            if quoted:
                if escaped:
                    escaped = False
                elif ch == '\\':
                    escaped = True
                elif ch == '"':
                    quoted = False
            elif ch == '"':
                quoted = True
            elif ch in '[{':
                depth += 1
                if depth > MAX_JSON_DEPTH:
                    raise ValueError("JSON depth limit")
            elif ch in ']}':
                depth -= 1
                if depth < 0:
                    raise ValueError("Unbalanced JSON containers")
        result = json.loads(text, object_pairs_hook=_pairs, parse_constant=_constant,
                            parse_float=_float, parse_int=_integer)
        # Iterative traversal: no second recursive walk or surrogate replacement.
        pending = [result]
        while pending:
            item = pending.pop()
            if isinstance(item, str):
                item.encode('utf-8', errors='strict')
            elif isinstance(item, dict):
                for key in item:
                    key.encode('utf-8', errors='strict')
                pending.extend(item.values())
            elif isinstance(item, list):
                pending.extend(item)
        return result
    except (ValueError, UnicodeError, RecursionError, OverflowError):
        raise ValueError("Invalid or ambiguous WinInspect JSON response") from None
