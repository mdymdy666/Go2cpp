/**
 * @file test_error_paths.cpp
 * @brief JSON parser error-path regression: trailing comma / missing comma /
 *        empty array / nested fallback.
 *
 * Why this file exists
 * --------------------
 * An earlier optimization added scalar-array support to the flat-object fast
 * path (`BasicParser::TryParseFlatObjectBody`) and was rolled back because it
 * accepted `{"a":[1,],"b":2}` (trailing comma) and lost the `kTrailingComma`
 * semantic (see docs/reports/t3/json-vs-simdjson.md section 6.3). The four
 * cases below are the regression net for any future re-work of that fast path:
 *
 *   1. trailing comma : `{"a":[1,]}`      -> kTrailingComma
 *   2. missing comma  : `{"a":[1 2]}`     -> kUnexpectedChar
 *   3. empty array    : `{"a":[]}`        -> accepted, Size() == 0
 *   4. nested fallback: `{"a":[[1]]}`     -> accepted (fast path bails out to
 *                                           the general state machine)
 *
 * Every case is also exercised *after* at least one scalar member, so the
 * fast path has already written nodes before it bails out and the general
 * state machine has to re-parse from the start (`{"a":1,"b":[2,]}`).
 *
 * Contract notes recorded here (current behavior at HEAD, not aspirational):
 * - error offsets point at the offending byte (`]` / second value), not at
 *   the value start;
 * - `allow_trailing_comma=true` accepts all four trailing-comma inputs and
 *   yields the same structure as the comma-free variant;
 * - number overflow never produces infinity: `1e400` degrades to Decimal;
 * - `kCollect` recovery handles both value-level errors (`@`, `01`, `tru`) and
 *   separator-level errors (trailing/missing comma, defects P2-D1/D2); the
 *   recovered document keeps the surrounding members and `Errors()` carries
 *   the exact failure kind plus byte offset (see `CheckRecoverySeparator`).
 *
 * The file is plain ASCII on purpose (source-encoding agnostic on MSVC).
 */

#include <cstddef>
#include <cstdio>
#include <string_view>

#include "go2cpp/error/legacy.hpp"
#include "go2cpp/json/config.hpp"
#include "go2cpp/json/document.hpp"
#include "go2cpp/json/error.hpp"
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/value.hpp"

namespace {

std::size_t g_checks = 0;
std::size_t g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, \
                   #cond);                                                   \
      ++g_failures;                                                          \
    }                                                                        \
  } while (false)

using go2cpp::ErrorPtr;
using go2cpp::json::Document;
using go2cpp::json::ErrorPolicy;
using go2cpp::json::JsonError;
using go2cpp::json::JsonFailure;
using go2cpp::json::Parser;
using go2cpp::json::ParserConfig;

/// Parse `text` into caller-owned outputs; returns the parser verdict.
bool ParseText(std::string_view text, Document& doc, ErrorPtr& error,
               const ParserConfig& config = ParserConfig{}) {
  Parser parser;
  return parser.Parse(text, doc, error, config);
}

const JsonError* FailureOf(const ErrorPtr& error) {
  return dynamic_cast<const JsonError*>(error.get());
}

/// Assert rejection with an exact failure kind and byte offset, and assert the
/// failed parse leaves an empty document (Parse() must clear on failure).
#define CHECK_REJECT(text_literal, expected_failure, expected_offset)              \
  do {                                                                             \
    Document doc_;                                                                  \
    ErrorPtr error_;                                                                \
    const bool ok_ = ParseText((text_literal), doc_, error_);                       \
    const JsonError* failure_ = FailureOf(error_);                                  \
    ++g_checks;                                                                     \
    if (ok_) {                                                                      \
      std::fprintf(stderr, "CHECK failed at %s:%d: accepted \"%s\"\n", __FILE__,    \
                   __LINE__, (text_literal));                                       \
      ++g_failures;                                                                 \
    } else {                                                                        \
      ++g_checks;                                                                   \
      if (failure_ == nullptr || failure_->Failure() != (expected_failure)) {       \
        std::fprintf(stderr, "CHECK failed at %s:%d: \"%s\" wrong failure\n",       \
                     __FILE__, __LINE__, (text_literal));                           \
        ++g_failures;                                                               \
      }                                                                             \
      ++g_checks;                                                                   \
      if (failure_ == nullptr || failure_->Offset() != (expected_offset)) {         \
        std::fprintf(stderr, "CHECK failed at %s:%d: \"%s\" offset %zu != %zu\n",   \
                     __FILE__, __LINE__, (text_literal),                            \
                     failure_ != nullptr ? failure_->Offset() : ~std::size_t{0},    \
                     static_cast<std::size_t>(expected_offset));                    \
        ++g_failures;                                                               \
      }                                                                             \
      ++g_checks;                                                                   \
      if (doc_.ValueCount() != 0 || !doc_.Root().IsNull()) {                        \
        std::fprintf(stderr, "CHECK failed at %s:%d: \"%s\" left a partial doc\n",  \
                     __FILE__, __LINE__, (text_literal));                           \
        ++g_failures;                                                               \
      }                                                                             \
    }                                                                               \
  } while (false)

// ---------------------------------------------------------------------------
// 1. trailing comma
// ---------------------------------------------------------------------------
void CheckTrailingComma() {
  std::printf("[1] trailing comma\n");
  // Byte offsets: `]` / `}` right after the comma is the reported position.
  CHECK_REJECT("{\"a\":[1,]}", JsonFailure::kTrailingComma, 8);
  CHECK_REJECT("[1,]", JsonFailure::kTrailingComma, 3);
  CHECK_REJECT("{\"a\":1,}", JsonFailure::kTrailingComma, 7);
  CHECK_REJECT("{\"a\":{\"b\":1,}}", JsonFailure::kTrailingComma, 12);
  // Fast path already consumed scalar members `a`/`b`: it must bail out and
  // the general state machine must still report the exact same failure.
  CHECK_REJECT("{\"a\":1,\"b\":[2,]}", JsonFailure::kTrailingComma, 14);

  // allow_trailing_comma=true: all of the above become valid, with the same
  // shape as the comma-free variants.
  ParserConfig lenient;
  lenient.allow_trailing_comma = true;
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,]}", doc, error, lenient));
    CHECK(doc.Root().IsObject());
    CHECK(doc.Root().Size() == 1);
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 1);
    CHECK(doc.Root()["a"].At(0).As<int>() == 1);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":{\"b\":1,}}", doc, error, lenient));
    CHECK(doc.Root()["a"].Size() == 1);
    CHECK(doc.Root()["a"]["b"].As<int>() == 1);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,\"b\":[2,]}", doc, error, lenient));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["b"].At(0).As<int>() == 2);
  }
}

// ---------------------------------------------------------------------------
// 2. missing comma
// ---------------------------------------------------------------------------
void CheckMissingComma() {
  std::printf("[2] missing comma\n");
  // The offset is the first byte of the second value (where a comma or the
  // closing bracket was required).
  CHECK_REJECT("{\"a\":[1 2]}", JsonFailure::kUnexpectedChar, 8);
  CHECK_REJECT("[1 2]", JsonFailure::kUnexpectedChar, 3);
  CHECK_REJECT("{\"a\":1 \"b\":2}", JsonFailure::kUnexpectedChar, 7);
  CHECK_REJECT("{\"a\":{\"b\":1 \"c\":2}}", JsonFailure::kUnexpectedChar, 12);
  // Same input but with the array behind scalar members: still exact.
  CHECK_REJECT("{\"a\":1,\"b\":[2 3]}", JsonFailure::kUnexpectedChar, 14);
  // Double comma is a missing-value error, not a trailing-comma error.
  CHECK_REJECT("{\"a\":[1,,2]}", JsonFailure::kUnexpectedChar, 8);
}

// ---------------------------------------------------------------------------
// 3. empty array (and empty object)
// ---------------------------------------------------------------------------
void CheckEmptyArray() {
  std::printf("[3] empty array\n");
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[]}", doc, error));
    CHECK(doc.Root().Size() == 1);
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 0);
    CHECK(doc.ValueCount() == 2);  // root object + empty array
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("[]", doc, error));
    CHECK(doc.Root().IsArray());
    CHECK(doc.Root().Size() == 0);
    CHECK(doc.ValueCount() == 1);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":{}}", doc, error));
    CHECK(doc.Root()["a"].IsObject());
    CHECK(doc.Root()["a"].Size() == 0);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("[[],{}]", doc, error));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root().At(0).IsArray());
    CHECK(doc.Root().At(0).Size() == 0);
    CHECK(doc.Root().At(1).IsObject());
    CHECK(doc.Root().At(1).Size() == 0);
  }
  // Empty containers inside an object that the fast path must reject and the
  // general state machine must rebuild (fast path only accepts scalars).
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[[],{}]}", doc, error));
    CHECK(doc.Root()["a"].Size() == 2);
    CHECK(doc.Root()["a"].At(0).Size() == 0);
    CHECK(doc.Root()["a"].At(1).Size() == 0);
  }
  // Empty array followed by trailing comma is still rejected.
  CHECK_REJECT("{\"a\":[],}", JsonFailure::kTrailingComma, 8);

  // D3: non-empty scalar arrays stay on the fast path (no fallback).
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,2,3],\"b\":4}", doc, error));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 3);
    CHECK(doc.Root()["a"].At(0).As<int>() == 1);
    CHECK(doc.Root()["a"].At(2).As<int>() == 3);
    CHECK(doc.Root()["b"].As<int>() == 4);
    CHECK(doc.ValueCount() == 6);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[true,null,-2.5]}", doc, error));
    CHECK(doc.Root()["a"].Size() == 3);
    CHECK(doc.Root()["a"].At(0).As<bool>());
    CHECK(doc.Root()["a"].At(1).IsNull());
    CHECK(doc.Root()["a"].At(2).As<double>() == -2.5);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,\"b\":[],\"c\":[2]}", doc, error));
    CHECK(doc.Root()["b"].Size() == 0);
    CHECK(doc.Root()["c"].At(0).As<int>() == 2);
    CHECK(doc.ValueCount() == 5);
  }
}

// ---------------------------------------------------------------------------
// 4. nested fallback (fast path -> general state machine)
// ---------------------------------------------------------------------------
void CheckNestedFallback() {
  std::printf("[4] nested fallback\n");
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[[1]]}", doc, error));
    CHECK(doc.Root().IsObject());
    CHECK(doc.Root().Size() == 1);
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 1);
    CHECK(doc.Root()["a"].At(0).IsArray());
    CHECK(doc.Root()["a"].At(0).Size() == 1);
    CHECK(doc.Root()["a"].At(0).At(0).As<int>() == 1);
    CHECK(doc.ValueCount() == 4);  // object + array + array + int
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("[[1,2],[3]]", doc, error));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root().At(0).Size() == 2);
    CHECK(doc.Root().At(0).At(1).As<int>() == 2);
    CHECK(doc.Root().At(1).At(0).As<int>() == 3);
  }
  // Scalars first, nesting second: the fast path bails after writing `a`,
  // then the general state machine re-parses the whole object.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,\"b\":[[2]]}", doc, error));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].As<int>() == 1);
    CHECK(doc.Root()["b"].At(0).At(0).As<int>() == 2);
    CHECK(doc.ValueCount() == 5);
  }
  // Control: a pure scalar flat object still parses (fast path success case).
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,\"b\":2}", doc, error));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ValueCount() == 3);
  }
  // Matrix of the four cases under one root object: all four behaviors must
  // coexist in a single parse.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"empty\":[],\"nested\":[[1]],\"flat\":2}", doc, error));
    CHECK(doc.Root().Size() == 3);
    CHECK(doc.Root()["empty"].Size() == 0);
    CHECK(doc.Root()["nested"].At(0).At(0).As<int>() == 1);
    CHECK(doc.Root()["flat"].As<int>() == 2);
  }
}

// ---------------------------------------------------------------------------
// 5. number overflow stays out of the four paths but guards the same fast path
// ---------------------------------------------------------------------------
void CheckNumberOverflow() {
  std::printf("[5] number overflow (fast-path companion)\n");
  // Huge exponent is rejected; a finite overflow degrades to Decimal, never inf.
  // D5: 语法合法但 double/Decimal 都装不下 -> 独立的范围错误。
  CHECK_REJECT("1e999999999", JsonFailure::kNumberOutOfRange, 0);
  CHECK_REJECT("1e-999999999", JsonFailure::kNumberOutOfRange, 0);
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("1e400", doc, error));
    CHECK(doc.Root().IsDecimal());
    CHECK(!doc.Root().IsNull());
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,\"b\":123456789012345678901234567890}", doc, error));
    CHECK(doc.Root()["a"].As<int>() == 1);
    CHECK(doc.Root()["b"].IsDecimal());
  }
  // int64 boundary: INT64_MIN fits, INT64_MIN-1 degrades to Decimal.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("-9223372036854775808", doc, error));
    CHECK(doc.Root().IsInt());
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("-9223372036854775809", doc, error));
    CHECK(doc.Root().IsDecimal());
  }
}

// ---------------------------------------------------------------------------
// 6. recovery mode: separator-level errors (P2-D1/D2)
// ---------------------------------------------------------------------------
/// Assert that `doc.Errors()[index]` is a JsonError with the expected failure
/// kind and byte offset.
#define CHECK_ERROR_AT(doc_, index_, expected_failure_, expected_offset_)              \
  do {                                                                                 \
    const JsonError* recorded_ =                                                       \
        (doc_).ErrorCount() > static_cast<std::size_t>(index_)                         \
            ? FailureOf((doc_).Errors()[static_cast<std::size_t>(index_)])             \
            : nullptr;                                                                 \
    ++g_checks;                                                                        \
    if (recorded_ == nullptr || recorded_->Failure() != (expected_failure_)) {         \
      std::fprintf(stderr, "CHECK failed at %s:%d: error[%d] wrong kind\n", __FILE__,  \
                   __LINE__, (index_));                                                \
      ++g_failures;                                                                    \
    }                                                                                  \
    ++g_checks;                                                                        \
    if (recorded_ == nullptr || recorded_->Offset() != (expected_offset_)) {           \
      std::fprintf(stderr, "CHECK failed at %s:%d: error[%d] wrong offset\n", __FILE__, \
                   __LINE__, (index_));                                                \
      ++g_failures;                                                                    \
    }                                                                                  \
  } while (false)

void CheckRecoverySeparator() {
  std::printf("[6] recovery mode (kCollect)\n");
  ParserConfig config;
  config.error_policy = ErrorPolicy::kCollect;
  config.max_errors = 16;

  // Positive control: value-level errors are recovered, siblings survive.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":@,\"b\":2}", doc, error, config));
    CHECK(doc.Root().IsObject());
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].IsNull());
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ErrorCount() == 1);
  }

  // P2-D1: trailing comma inside an array member. The array closes at `]` with
  // one element, the sibling member `b` still parses, and the error is
  // recorded with the exact kind and offset.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,],\"b\":2}", doc, error, config));
    CHECK(doc.Root().IsObject());
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 1);
    CHECK(doc.Root()["a"].At(0).As<int>() == 1);
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 8);
  }

  // P2-D2: missing comma between array elements: both elements survive.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1 2],\"b\":3}", doc, error, config));
    CHECK(doc.Root()["a"].IsArray());
    CHECK(doc.Root()["a"].Size() == 2);
    CHECK(doc.Root()["a"].At(0).As<int>() == 1);
    CHECK(doc.Root()["a"].At(1).As<int>() == 2);
    CHECK(doc.Root()["b"].As<int>() == 3);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kUnexpectedChar, 8);
  }

  // Object forms: missing comma between members and trailing comma at the end
  // of the object.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1 \"b\":2}", doc, error, config));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].As<int>() == 1);
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kUnexpectedChar, 7);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":1,}", doc, error, config));
    CHECK(doc.Root().Size() == 1);
    CHECK(doc.Root()["a"].As<int>() == 1);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 7);
  }

  // Nested container: the inner object's trailing comma must not swallow the
  // outer sibling member.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":{\"b\":1,},\"c\":3}", doc, error, config));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"]["b"].As<int>() == 1);
    CHECK(doc.Root()["c"].As<int>() == 3);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 12);
  }

  // Root array trailing comma closes the document.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("[1,]", doc, error, config));
    CHECK(doc.Root().IsArray());
    CHECK(doc.Root().Size() == 1);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 3);
  }

  // Container values followed by a missing comma: the "after value" states
  // must recover too (object member and array element).
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":{} \"b\":2}", doc, error, config));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["a"].IsObject());
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kUnexpectedChar, 8);
  }
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("[[1] [2]]", doc, error, config));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root().At(0).Size() == 1);
    CHECK(doc.Root().At(1).At(0).As<int>() == 2);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kUnexpectedChar, 5);
  }

  // Multiple separator errors in one document: both recorded in order, and
  // every later member still parses.
  {
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,],\"b\":[2 3],\"c\":4}", doc, error, config));
    CHECK(doc.Root().Size() == 3);
    CHECK(doc.Root()["a"].Size() == 1);
    CHECK(doc.Root()["b"].Size() == 2);
    CHECK(doc.Root()["c"].As<int>() == 4);
    CHECK(doc.ErrorCount() == 2);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 8);
    CHECK_ERROR_AT(doc, 1, JsonFailure::kUnexpectedChar, 17);
  }

  // kSkipValue keeps only the first recorded error while still recovering the
  // following separator errors.
  {
    ParserConfig skip;
    skip.error_policy = ErrorPolicy::kSkipValue;
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,],\"b\":[2 3],\"c\":4}", doc, error, skip));
    CHECK(doc.Root().Size() == 3);
    CHECK(doc.Root()["c"].As<int>() == 4);
    CHECK(doc.ErrorCount() == 1);
    CHECK_ERROR_AT(doc, 0, JsonFailure::kTrailingComma, 8);
  }

  // max_errors == 0: recover without recording (existing contract).
  {
    ParserConfig quiet;
    quiet.error_policy = ErrorPolicy::kCollect;
    quiet.max_errors = 0;
    Document doc;
    ErrorPtr error;
    CHECK(ParseText("{\"a\":[1,],\"b\":2}", doc, error, quiet));
    CHECK(doc.Root().Size() == 2);
    CHECK(doc.Root()["b"].As<int>() == 2);
    CHECK(doc.ErrorCount() == 0);
    CHECK(FailureOf(error) == nullptr);
  }

  // Control: default kAbort keeps first-error-fail semantics with the same
  // kind and offset as before the fix.
  {
    Document doc;
    ErrorPtr error;
    CHECK(!ParseText("{\"a\":[1,],\"b\":2}", doc, error));
    CHECK(doc.Root().IsNull());
    CHECK(doc.ErrorCount() == 0);
    const JsonError* failure = FailureOf(error);
    CHECK(failure != nullptr && failure->Failure() == JsonFailure::kTrailingComma);
    CHECK(failure != nullptr && failure->Offset() == 8);
  }
}

}  // namespace

int main() {
  std::printf("go2cpp json error-path regression\n");
  CheckTrailingComma();
  CheckMissingComma();
  CheckEmptyArray();
  CheckNestedFallback();
  CheckNumberOverflow();
  CheckRecoverySeparator();

  if (g_failures != 0) {
    std::fprintf(stderr, "FAILED: %zu check(s) failed out of %zu\n", g_failures, g_checks);
    return 1;
  }
  std::printf("ALL TESTS PASSED (%zu checks)\n", g_checks);
  return 0;
}
