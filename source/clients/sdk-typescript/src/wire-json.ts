/**
 * Strict wire decoder matching WinInspect's bounded native/Python JSON
 * acceptance rules. The two separately distributed client packages carry an
 * identical copy; test_ts_wire_boundaries.mjs enforces that relationship.
 *
 * JSON.parse remains the value materializer. This grammar pass rejects decoded
 * duplicate keys, invalid Unicode scalars, excessive nesting and numbers that
 * overflow or underflow binary64 before JSON.parse can erase that evidence.
 * Finite numbers retain JavaScript Number precision, including its rounding of
 * integers outside the interoperable safe-integer range. This is not identity
 * validation, nested result-schema validation, or a CPU-time guarantee.
 */
export const MAX_JSON_BYTES = 10 * 1024 * 1024;
export const MAX_JSON_DEPTH = 256;

function invalid(): never {
  throw new Error('Invalid or ambiguous WinInspect JSON response');
}

function scalarString(value: string): void {
  for (let i = 0; i < value.length; ++i) {
    const code = value.charCodeAt(i);
    if (code >= 0xd800 && code <= 0xdbff) {
      if (++i >= value.length) invalid();
      const low = value.charCodeAt(i);
      if (low < 0xdc00 || low > 0xdfff) invalid();
    } else if (code >= 0xdc00 && code <= 0xdfff) invalid();
  }
}

/** Reject scalar coercion before JSON.stringify erases the original value.
 * Ordinary optional-undefined/toJSON behavior remains JSON.stringify's own;
 * the emitted request is checked again by strictWireJson before socket.write.
 */
export function wireJsonReplacer(key: string, value: unknown): unknown {
  scalarString(key);
  if (typeof value === 'string') scalarString(value);
  if (typeof value === 'number' && !Number.isFinite(value)) invalid();
  return value;
}

export function strictWireJson(payload: Uint8Array): unknown {
  try {
    if (payload.byteLength > MAX_JSON_BYTES) invalid();
    // Preserve a received BOM so the JSON grammar rejects it, like the other
    // clients; the default TextDecoder behavior would silently remove it.
    const text = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(payload);
    let position = 0;
    const digit = (char: string | undefined): boolean =>
      char !== undefined && char >= '0' && char <= '9';
    function whitespace(): void {
      while (' \t\r\n'.includes(text[position] ?? '\0')) ++position;
    }
    function string(): string {
      const start = position;
      if (text[position++] !== '"') invalid();
      while (position < text.length) {
        const char = text[position++];
        if (char === '"') {
          const value: unknown = JSON.parse(text.slice(start, position));
          if (typeof value !== 'string') invalid();
          scalarString(value);
          return value;
        }
        if (char === '\\') {
          // JSON.parse of this exact token checks every escape and hex digit.
          // Skip the escaped code unit so an escaped quote cannot end it.
          if (position >= text.length) invalid();
          ++position;
        } else if (char.charCodeAt(0) < 0x20) invalid();
      }
      return invalid();
    }
    function number(): void {
      const start = position;
      if (text[position] === '-') ++position;
      if (text[position] === '0') ++position;
      else {
        if (!digit(text[position])) invalid();
        while (digit(text[position])) ++position;
      }
      if (text[position] === '.') {
        ++position;
        if (!digit(text[position])) invalid();
        while (digit(text[position])) ++position;
      }
      const significandEnd = position;
      if (text[position] === 'e' || text[position] === 'E') {
        ++position;
        if (text[position] === '+' || text[position] === '-') ++position;
        if (!digit(text[position])) invalid();
        while (digit(text[position])) ++position;
      }
      const value = Number(text.slice(start, position));
      if (!Number.isFinite(value) ||
          (value === 0 && /[1-9]/.test(text.slice(start, significandEnd)))) invalid();
    }
    function value(depth: number): void {
      whitespace();
      const char = text[position];
      if (char === '{' || char === '[') {
        if (depth >= MAX_JSON_DEPTH) invalid();
        ++position;
        whitespace();
        const end = char === '{' ? '}' : ']';
        if (text[position] === end) { ++position; return; }
        const keys = new Set<string>();
        while (true) {
          if (char === '{') {
            whitespace();
            const key = string();
            if (keys.has(key)) invalid();
            keys.add(key);
            whitespace();
            if (text[position++] !== ':') invalid();
          }
          value(depth + 1);
          whitespace();
          const separator = text[position++];
          if (separator === end) return;
          if (separator !== ',') invalid();
        }
      }
      if (char === '"') { string(); return; }
      if (char === '-' || digit(char)) { number(); return; }
      for (const literal of ['true', 'false', 'null']) {
        if (text.startsWith(literal, position)) {
          position += literal.length;
          return;
        }
      }
      invalid();
    }
    value(0);
    whitespace();
    if (position !== text.length) invalid();
    return JSON.parse(text);
  } catch {
    // Engine parse exceptions can disclose an untrusted payload fragment.
    return invalid();
  }
}
