const AGE_AMBIGUOUS_PATTERNS = [
  /(?:^|[^0-9])1[0-7]\s*(?:歲|歳|才|yo|y\/o|years?\s*old|yrs?)(?:[^0-9]|$)/i,
  /10代/i,
  /本物\s*1[○●0-9]\s*(?:歳|才)/i,
  /20[0-9][○●xX＊*]/i,
  /\b(?:teen|underage|minor)\b/i
];

export function shouldExcludeForSafety(relativePath) {
  return AGE_AMBIGUOUS_PATTERNS.some((pattern) => pattern.test(relativePath));
}
