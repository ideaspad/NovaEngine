#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <utility>

#include "test_harness.hpp"
#include "../hash/flat_hash_map.hpp"
#include "../text/string.hpp"
#include "../text/string_name.hpp"
#include "../text/string_view.hpp"
#include "../text/utf8.hpp"

namespace nova::test {

namespace {

uint64_t ConstantCollisionHash(void* /*context*/, const char* /*data*/, size_t /*size*/,
                               uint64_t /*seed*/) noexcept {
    return 42;
}

void Utf8ValidationRoundTrip(TestContext& context) {
    const uint32_t codePoints[] = {0x41u, 0xE9u, 0x4E2Du, 0x6587u, 0x1F600u, 0x0u};
    const uint32_t expectedLengths[] = {1u, 2u, 3u, 3u, 4u, 1u};
    uint8_t encoded[32] = {};
    size_t length = 0;
    for (int i = 0; i < 6; ++i) {
        uint8_t temporary[4] = {};
        const uint32_t encodedLength = EncodeUtf8(codePoints[i], temporary);
        NOVA_CHECK(context, encodedLength == expectedLengths[i]);
        if (encodedLength != 0) {
            memcpy(encoded + length, temporary, encodedLength);
            length += encodedLength;
        }
    }
    NOVA_CHECK(context, length == 14);
    const Utf8Validation validation = ValidateUtf8(encoded, length);
    NOVA_CHECK(context, validation.IsValid() && validation.error == Utf8Error::Ok);
    NOVA_CHECK(context, validation.codePointCount == 6 && validation.byteCount == length);
    size_t offset = 0;
    size_t index = 0;
    uint8_t reencoded[32] = {};
    size_t reencodedLength = 0;
    while (offset < length) {
        const Utf8Decoded decoded = DecodeUtf8(encoded, length, offset);
        NOVA_CHECK(context, decoded.error == Utf8Error::Ok);
        NOVA_CHECK(context, decoded.codePoint == codePoints[index]);
        NOVA_CHECK(context, decoded.byteLength == expectedLengths[index]);
        uint8_t temporary[4] = {};
        const uint32_t roundTripLength = EncodeUtf8(decoded.codePoint, temporary);
        memcpy(reencoded + reencodedLength, temporary, roundTripLength);
        reencodedLength += roundTripLength;
        offset += decoded.byteLength;
        ++index;
    }
    NOVA_CHECK(context, index == 6 && offset == length && reencodedLength == length);
    NOVA_CHECK(context, memcmp(encoded, reencoded, length) == 0);

    uint8_t temporary[4] = {};
    NOVA_CHECK(context, EncodeUtf8(0x4E2Du, temporary) == 3);
    NOVA_CHECK(context, temporary[0] == 0xE4u && temporary[1] == 0xB8u && temporary[2] == 0xADu);
    NOVA_CHECK(context, EncodeUtf8(0x1F600u, temporary) == 4);
    NOVA_CHECK(context, temporary[0] == 0xF0u && temporary[1] == 0x9Fu &&
                           temporary[2] == 0x98u && temporary[3] == 0x80u);
    NOVA_CHECK(context, EncodeUtf8(0x7FFu, temporary) == 2);
    NOVA_CHECK(context, EncodeUtf8(0x800u, temporary) == 3);
    NOVA_CHECK(context, EncodeUtf8(0x10FFFFu, temporary) == 4);
    NOVA_CHECK(context, EncodeUtf8(0xD800u, temporary) == 0);
    NOVA_CHECK(context, EncodeUtf8(0xDFFFu, temporary) == 0);
    NOVA_CHECK(context, EncodeUtf8(0x110000u, temporary) == 0);
    NOVA_CHECK(context, EncodeUtf8(0x41u, nullptr) == 0);

    const char withNul[] = {'a', '\0', 'b'};
    const Utf8Validation nulValidation = ValidateUtf8(withNul, 3);
    NOVA_CHECK(context, nulValidation.IsValid() && nulValidation.codePointCount == 3);
    NOVA_CHECK(context, StringView(withNul, 3).ContainsEmbeddedNul());
    NOVA_CHECK(context, StringView(withNul, 3).CheckUtf8().IsValid());
    NOVA_CHECK(context, ValidateUtf8(static_cast<const char*>(nullptr), 0).IsValid());
    NOVA_CHECK(context, ValidateUtf8(static_cast<const char*>(nullptr), 0).codePointCount == 0);
    NOVA_CHECK(context, ValidateUtf8("", 0).IsValid());
}

void Utf8RejectionsReportOffsets(TestContext& context) {
    auto expect = [&](const uint8_t* bytes, size_t size, Utf8Error error, size_t errorOffset,
                      size_t codePointsBefore) {
        const Utf8Validation validation = ValidateUtf8(bytes, size);
        NOVA_CHECK(context, validation.error == error);
        NOVA_CHECK(context, validation.errorOffset == errorOffset);
        NOVA_CHECK(context, validation.codePointCount == codePointsBefore);
        NOVA_CHECK(context, !validation.IsValid());
    };
    const uint8_t truncated2[] = {0x41, 0xC3};
    expect(truncated2, 2, Utf8Error::TruncatedSequence, 1, 1);
    const uint8_t truncated3[] = {'A', 'B', 0xE4, 0xB8};
    expect(truncated3, 4, Utf8Error::TruncatedSequence, 2, 2);
    const uint8_t truncated4[] = {0xE4, 0xB8, 0xAD, 0xF0, 0x9F, 0x98};
    expect(truncated4, 6, Utf8Error::TruncatedSequence, 3, 1);
    const uint8_t badContinuation[] = {0x41, 0xE4, 0x41, 0xAD};
    expect(badContinuation, 4, Utf8Error::InvalidContinuation, 1, 1);
    const uint8_t overlong2[] = {0xC0, 0x80};
    expect(overlong2, 2, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t overlong3[] = {0xE0, 0x80, 0x80};
    expect(overlong3, 3, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t overlong4[] = {0xF0, 0x80, 0x80, 0x80};
    expect(overlong4, 4, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t surrogate[] = {0xED, 0xA0, 0x80};
    expect(surrogate, 3, Utf8Error::SurrogateCodePoint, 0, 0);
    const uint8_t surrogateTail[] = {0x41, 0xED, 0xBF, 0xBF};
    expect(surrogateTail, 4, Utf8Error::SurrogateCodePoint, 1, 1);
    const uint8_t outOfRange[] = {0xF4, 0x90, 0x80, 0x80};
    expect(outOfRange, 4, Utf8Error::CodePointOutOfRange, 0, 0);
    const uint8_t invalidLeadContinuation[] = {0x80};
    expect(invalidLeadContinuation, 1, Utf8Error::InvalidLeadByte, 0, 0);
    const uint8_t invalidLeadFF[] = {0x41, 0xFF};
    expect(invalidLeadFF, 2, Utf8Error::InvalidLeadByte, 1, 1);
    const uint8_t badThirdByte[] = {0x41, 0x42, 0xE4, 0xB8, 0x41};
    expect(badThirdByte, 5, Utf8Error::InvalidContinuation, 2, 2);

    const Utf8Decoded tailDecode = DecodeUtf8(truncated2, 2, 1);
    NOVA_CHECK(context, tailDecode.error == Utf8Error::TruncatedSequence && tailDecode.byteLength == 0);
    const Utf8Decoded pastEnd = DecodeUtf8(truncated2, 2, 2);
    NOVA_CHECK(context, pastEnd.error == Utf8Error::TruncatedSequence);
    const Utf8Decoded nullDecode = DecodeUtf8(nullptr, 0, 0);
    NOVA_CHECK(context, nullDecode.error == Utf8Error::TruncatedSequence);
    expect(nullptr, 2, Utf8Error::InvalidLeadByte, 0, 0);
    const uint8_t maxCodePoint[] = {0xF4, 0x8F, 0xBF, 0xBF};
    const Utf8Validation maxValidation = ValidateUtf8(maxCodePoint, 4);
    NOVA_CHECK(context, maxValidation.IsValid() && maxValidation.codePointCount == 1);
    const Utf8Decoded maxDecoded = DecodeUtf8(maxCodePoint, 4, 0);
    NOVA_CHECK(context, maxDecoded.error == Utf8Error::Ok && maxDecoded.codePoint == 0x10FFFFu);

    // R7 UTF-8 boundary hardening: overlong boundaries, surrogate boundaries, >U+10FFFF & invalid leads.
    const uint8_t overlong2Max[] = {0xC1u, 0xBFu};
    expect(overlong2Max, 2, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t overlong3Max[] = {0xE0u, 0x9Fu, 0xBFu};
    expect(overlong3Max, 3, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t overlong4Max[] = {0xF0u, 0x8Fu, 0xBFu, 0xBFu};
    expect(overlong4Max, 4, Utf8Error::OverlongEncoding, 0, 0);
    const uint8_t beforeSurrogate[] = {0xEDu, 0x9Fu, 0xBFu};
    const Utf8Decoded beforeSurrDec = DecodeUtf8(beforeSurrogate, 3, 0);
    NOVA_CHECK(context, beforeSurrDec.error == Utf8Error::Ok && beforeSurrDec.codePoint == 0xD7FFu);
    const uint8_t afterSurrogate[] = {0xEEu, 0x80u, 0x80u};
    const Utf8Decoded afterSurrDec = DecodeUtf8(afterSurrogate, 3, 0);
    NOVA_CHECK(context, afterSurrDec.error == Utf8Error::Ok && afterSurrDec.codePoint == 0xE000u);
    const uint8_t invalidLeadF5[] = {0xF5u, 0x80u, 0x80u, 0x80u};
    expect(invalidLeadF5, 4, Utf8Error::InvalidLeadByte, 0, 0);
    const uint8_t validNonEmpty[] = {'A', 'B'};
    NOVA_CHECK(context, DecodeUtf8(validNonEmpty, 2, static_cast<size_t>(-1)).error == Utf8Error::TruncatedSequence);
}

void StringViewAndStringOwning(TestContext& context) {
    StringView empty;
    NOVA_CHECK(context, empty.IsEmpty() && empty.Data() == nullptr && empty.Size() == 0);
    StringView fromNull(nullptr, 5);
    NOVA_CHECK(context, fromNull.Size() == 0 && fromNull.Data() == nullptr);
    StringView hello("hello");
    NOVA_CHECK(context, hello.Size() == 5 && hello[0] == 'h' && hello[4] == 'o');
    StringView sub;
    NOVA_CHECK(context, hello.TrySubstr(1, 3, sub) && sub == StringView("ell"));
    NOVA_CHECK(context, hello.Substr(5, 0).IsEmpty() && hello.Substr(6, 0).IsEmpty());
    NOVA_CHECK(context, hello.TrySubstr(5, 0, sub) && sub.IsEmpty());
    NOVA_CHECK(context, !hello.TrySubstr(6, 0, sub));
    NOVA_CHECK(context, hello.Substr(3, 2) == StringView("lo"));
    NOVA_CHECK(context, hello.Substr(3, 3).IsEmpty());
    NOVA_CHECK(context, hello.StartsWith("he") && hello.EndsWith("lo"));
    NOVA_CHECK(context, !hello.StartsWith("hello!") && !hello.EndsWith("x"));
    NOVA_CHECK(context, hello == StringView("hello") && hello != StringView("hell"));
    StringView emptySub;
    NOVA_CHECK(context, emptySub.TrySubstr(0, 0, sub) && sub.IsEmpty() && sub.Data() == nullptr);
    const char withNul[] = {'x', '\0', 'y'};
    const StringView nulView(withNul, 3);
    NOVA_CHECK(context, nulView.Size() == 3 && nulView.ContainsEmbeddedNul());
    NOVA_CHECK(context, !hello.ContainsEmbeddedNul());
    NOVA_CHECK(context, nulView.CheckUtf8().IsValid() && nulView.CheckUtf8().codePointCount == 3);
    NOVA_CHECK(context, nulView.Substr(1, 1).Size() == 1 && nulView.Substr(1, 1)[0] == '\0');
    const StringView chinese("\xE4\xB8\xAD\xE6\x96\x87");
    NOVA_CHECK(context, chinese.Size() == 6 && chinese.CheckUtf8().IsValid() &&
                           chinese.CheckUtf8().codePointCount == 2);

    TestAllocator allocator;
    {
        String text(allocator.Context());
        NOVA_CHECK(context, text.IsEmpty() && text.Size() == 0 && text.Capacity() == 0);
        NOVA_CHECK(context, text.TryCStr() != nullptr && strcmp(text.TryCStr(), "") == 0);
        NOVA_CHECK(context, text.TryAssign(StringView("hello")));
        NOVA_CHECK(context, text.View() == StringView("hello") && text.Size() == 5);
        NOVA_CHECK(context, text.TryCStr() != nullptr && strcmp(text.TryCStr(), "hello") == 0);
        NOVA_CHECK(context, !text.ContainsEmbeddedNul() && text.CheckUtf8().IsValid());
        const uint64_t generationAfterFirst = text.StorageGeneration();
        NOVA_CHECK(context, text.TryAppend(StringView(" world")));
        NOVA_CHECK(context, text.View() == StringView("hello world"));
        NOVA_CHECK(context, text.StorageGeneration() >= generationAfterFirst);

        String source(allocator.Context());
        NOVA_CHECK(context, source.TryAssign(StringView("\xE4\xB8\xAD\xE6\x96\x87")));
        String copy(allocator.Context());
        NOVA_CHECK(context, copy.TryCopyFrom(source));
        source.Release();
        NOVA_CHECK(context, copy.View() == StringView("\xE4\xB8\xAD\xE6\x96\x87") && copy.Size() == 6);
        NOVA_CHECK(context, copy.CheckUtf8().IsValid() && copy.CheckUtf8().codePointCount == 2);
        copy.Release();

        String embedded(allocator.Context());
        NOVA_CHECK(context, embedded.TryAssign(StringView("abc")));
        NOVA_CHECK(context, !embedded.TryAssignCString(nulView));
        NOVA_CHECK(context, embedded.View() == StringView("abc"));
        NOVA_CHECK(context, !embedded.TryAppendCString(nulView));
        NOVA_CHECK(context, embedded.View() == StringView("abc"));
        NOVA_CHECK(context, embedded.TryAssign(nulView));
        NOVA_CHECK(context, embedded.Size() == 3 && embedded.ContainsEmbeddedNul());
        NOVA_CHECK(context, embedded.TryCStr() == nullptr);
        NOVA_CHECK(context, embedded.CheckUtf8().IsValid());
        NOVA_CHECK(context, !embedded.TryAssignCString(nulView));
        NOVA_CHECK(context, embedded.Size() == 3 && embedded.ContainsEmbeddedNul());
        NOVA_CHECK(context, embedded.TryAssignCString(StringView("plain")));
        NOVA_CHECK(context, embedded.TryCStr() != nullptr && strcmp(embedded.TryCStr(), "plain") == 0);
        NOVA_CHECK(context, !embedded.ContainsEmbeddedNul());

        const char* oldData = embedded.Data();
        const size_t oldCapacity = embedded.Capacity();
        const uint64_t oldGeneration = embedded.StorageGeneration();
        allocator.FailNext();
        NOVA_CHECK(context, !embedded.TryAssign(StringView("a longer replacement string that needs new storage")));
        NOVA_CHECK(context, embedded.View() == StringView("plain"));
        NOVA_CHECK(context, embedded.Data() == oldData && embedded.Capacity() == oldCapacity &&
                               embedded.StorageGeneration() == oldGeneration);
        allocator.FailNext();
        NOVA_CHECK(context, !embedded.TryAppend(StringView(" plus more text than capacity allows")));
        NOVA_CHECK(context, embedded.View() == StringView("plain") && embedded.Data() == oldData);
        allocator.AllowAll();
        NOVA_CHECK(context, embedded.TryAppend(StringView(" plus")));
        NOVA_CHECK(context, embedded.View() == StringView("plain plus"));

        String moved(std::move(embedded));
        NOVA_CHECK(context, embedded.IsEmpty());
        NOVA_CHECK(context, moved.View() == StringView("plain plus"));
        moved.Clear();
        NOVA_CHECK(context, moved.IsEmpty() && moved.TryCStr() != nullptr &&
                               strcmp(moved.TryCStr(), "") == 0);
        String emptyAssign(allocator.Context());
        NOVA_CHECK(context, emptyAssign.TryAssign(StringView("temp")));
        NOVA_CHECK(context, emptyAssign.TryAssign(StringView("")) && emptyAssign.IsEmpty());
        NOVA_CHECK(context, emptyAssign.TryAppend(StringView("")) && emptyAssign.IsEmpty());

        // Self-append and overlapping self-assign counterexamples.
        String aliasStr(allocator.Context());
        NOVA_CHECK(context, aliasStr.TryAssign(StringView("Nova")));
        NOVA_CHECK(context, aliasStr.TryAppend(aliasStr.View()));
        NOVA_CHECK(context, aliasStr.View() == StringView("NovaNova"));
        NOVA_CHECK(context, aliasStr.TryAppend(aliasStr.View().Substr(2, 4)));
        NOVA_CHECK(context, aliasStr.View() == StringView("NovaNovavaNo"));
        NOVA_CHECK(context, aliasStr.TryAssign(aliasStr.View().Substr(4, 8)));
        NOVA_CHECK(context, aliasStr.View() == StringView("NovavaNo"));
        NOVA_CHECK(context, aliasStr.TryAssign(aliasStr.View().Substr(1, 5)));
        NOVA_CHECK(context, aliasStr.View() == StringView("ovava"));

        // R7 String/StringView hardening: self-copy, self-move, embedded-NUL self-alias + realloc,
        // SIZE_MAX bounds, self-aliasing TrySubstr, and OOM rollback on self-append.
        NOVA_CHECK(context, aliasStr.TryCopyFrom(aliasStr));
        NOVA_CHECK(context, aliasStr.View() == StringView("ovava"));
        String* selfPtr = &aliasStr;
        aliasStr = std::move(*selfPtr);
        NOVA_CHECK(context, aliasStr.View() == StringView("ovava"));

        String nulAlias(allocator.Context());
        NOVA_CHECK(context, nulAlias.TryAssign(StringView("a\0bc", 4)));
        NOVA_CHECK(context, nulAlias.TryAppend(nulAlias.View()));
        NOVA_CHECK(context, nulAlias.Size() == 8 && nulAlias.View() == StringView("a\0bca\0bc", 8));
        NOVA_CHECK(context, nulAlias.ContainsEmbeddedNul() && nulAlias.TryCStr() == nullptr);
        NOVA_CHECK(context, nulAlias.TryAssign(nulAlias.View().Substr(1, 4)));
        NOVA_CHECK(context, nulAlias.Size() == 4 && nulAlias.View() == StringView("\0bca", 4));

        // Self-append OOM rollback preserves exact buffer, size, capacity, and generation.
        String oomSelf(allocator.Context());
        NOVA_CHECK(context, oomSelf.TryAssign(StringView("exact4")));
        const char* oomPtr = oomSelf.Data();
        const size_t oomCap = oomSelf.Capacity();
        const uint64_t oomGen = oomSelf.StorageGeneration();
        allocator.FailNext();
        NOVA_CHECK(context, !oomSelf.TryAppend(oomSelf.View()));
        allocator.AllowAll();
        NOVA_CHECK(context, oomSelf.View() == StringView("exact4") && oomSelf.Data() == oomPtr &&
                                oomSelf.Capacity() == oomCap && oomSelf.StorageGeneration() == oomGen);

        // StringView SIZE_MAX bounds, self-aliasing TrySubstr, and embedded-NUL prefix/suffix.
        const size_t maxSz = static_cast<size_t>(-1);
        StringView sv("abcdef");
        StringView svOut = sv;
        NOVA_CHECK(context, !sv.TrySubstr(1, maxSz, svOut) && svOut == sv);
        NOVA_CHECK(context, !sv.TrySubstr(maxSz, 0, svOut) && svOut == sv);
        NOVA_CHECK(context, sv.First(maxSz).IsEmpty() && sv.Last(maxSz).IsEmpty());
        NOVA_CHECK(context, sv.TrySubstr(2, 3, sv) && sv == StringView("cde"));
        const StringView nulFull("x\0yz\0w", 6);
        NOVA_CHECK(context, nulFull.StartsWith(StringView("x\0y", 3)) && !nulFull.StartsWith(StringView("x\0z", 3)));
        NOVA_CHECK(context, nulFull.EndsWith(StringView("z\0w", 3)) && !nulFull.EndsWith(StringView("z\0v", 3)));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
}

void StringInternInstanceScoped(TestContext& context) {
    TestAllocator allocator;
    StringName savedName;
    {
        StringInternTable table1(allocator.Context());
        StringInternTable table2(allocator.Context());
        NOVA_CHECK(context, table1.InstanceId() != table2.InstanceId());
        StringName first;
        NOVA_CHECK(context, table1.TryIntern(StringView("hello"), first));
        NOVA_CHECK(context, first.IsValid() && first.View() == StringView("hello"));
        NOVA_CHECK(context, first.Index() == 1 && first.Table() == &table1);
        StringName same;
        NOVA_CHECK(context, table1.TryIntern(StringView("hello"), same));
        NOVA_CHECK(context, same == first && same.Index() == first.Index() && table1.Count() == 1);
        StringName world;
        NOVA_CHECK(context, table1.TryIntern(StringView("world"), world));
        NOVA_CHECK(context, world != first && world.Index() == 2 && table1.Count() == 2);
        NOVA_CHECK(context, table1.Find(StringView("hello")) == first);
        NOVA_CHECK(context, !table1.Find(StringView("missing")).IsValid());
        NOVA_CHECK(context, table1.Count() == 2);
        const uint64_t attemptsBefore = allocator.Attempts();
        NOVA_CHECK(context, !table1.Find(StringView("missing")).IsValid());
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore);

        StringName otherHello;
        NOVA_CHECK(context, table2.TryIntern(StringView("hello"), otherHello));
        NOVA_CHECK(context, otherHello.Index() == 1 && first.Index() == 1);
        NOVA_CHECK(context, otherHello != first);
        NOVA_CHECK(context, otherHello.TableInstanceId() != first.TableInstanceId());
        NOVA_CHECK(context, otherHello.View() == StringView("hello"));
        NOVA_CHECK(context, table1.Count() == 2 && table2.Count() == 1);

        StringName nulA;
        StringName nulB;
        NOVA_CHECK(context, table1.TryIntern(StringView("x\0y", 3), nulA));
        NOVA_CHECK(context, table1.TryIntern(StringView("x\0z", 3), nulB));
        NOVA_CHECK(context, nulA != nulB);
        NOVA_CHECK(context, nulA.View() == StringView("x\0y", 3));
        NOVA_CHECK(context, nulB.View() == StringView("x\0z", 3));
        StringName reused;
        NOVA_CHECK(context, table1.TryIntern(StringView("x\0y", 3), reused) && reused == nulA);
        savedName = first;
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    {
        StringInternTable table3(allocator.Context());
        StringName fresh;
        NOVA_CHECK(context, table3.TryIntern(StringView("after"), fresh));
        NOVA_CHECK(context, fresh.View() == StringView("after"));
        NOVA_CHECK(context, fresh != savedName);
        NOVA_CHECK(context, fresh.TableInstanceId() != savedName.TableInstanceId());
        const StringName invalid;
        NOVA_CHECK(context, !invalid.IsValid() && invalid.Index() == 0);
        NOVA_CHECK(context, invalid.View().IsEmpty() && invalid.Hash() == 0 && invalid.Table() == nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    TestAllocator collisionAllocator;
    {
        StringInternTable table(collisionAllocator.Context(), &ConstantCollisionHash, nullptr, 123);
        NOVA_CHECK(context, table.BucketCount() == 0);
        const char* words[4] = {"alpha", "beta", "gamma", "delta"};
        StringName names[4];
        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(context, table.TryIntern(StringView(words[i]), names[i]));
            NOVA_CHECK(context, names[i].IsValid() && names[i].Hash() == 42);
            NOVA_CHECK(context, names[i].View() == StringView(words[i]));
        }
        NOVA_CHECK(context, table.Count() == 4);
        for (int i = 0; i < 4; ++i) {
            const StringName found = table.Find(StringView(words[i]));
            NOVA_CHECK(context, found == names[i] && found.View() == StringView(words[i]));
        }
        StringName duplicate;
        NOVA_CHECK(context, table.TryIntern(StringView("beta"), duplicate));
        NOVA_CHECK(context, duplicate == names[1] && table.Count() == 4);
        NOVA_CHECK(context, !table.Find(StringView("epsilon")).IsValid());
        StringName more[20];
        char wordBuffer[20][5] = {};
        for (int i = 0; i < 20; ++i) {
            wordBuffer[i][0] = 'k';
            wordBuffer[i][1] = static_cast<char>('a' + (i % 26));
            wordBuffer[i][2] = static_cast<char>('0' + (i / 10));
            wordBuffer[i][3] = static_cast<char>('0' + (i % 10));
            wordBuffer[i][4] = '\0';
            NOVA_CHECK(context, table.TryIntern(StringView(wordBuffer[i], 4), more[i]));
            NOVA_CHECK(context, more[i].View() == StringView(wordBuffer[i], 4));
        }
        NOVA_CHECK(context, table.Count() == 24);
        for (int i = 0; i < 20; ++i) {
            NOVA_CHECK(context, table.Find(StringView(wordBuffer[i], 4)) == more[i]);
        }
        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(context, table.Find(StringView(words[i])) == names[i]);
        }
        collisionAllocator.FailNext();
        StringName failed;
        NOVA_CHECK(context, !table.TryIntern(StringView("cannot-allocate"), failed));
        NOVA_CHECK(context, !failed.IsValid() && table.Count() == 24);
        for (int i = 0; i < 4; ++i) {
            NOVA_CHECK(context, table.Find(StringView(words[i])) == names[i]);
        }
        collisionAllocator.AllowAll();
        StringName retry;
        NOVA_CHECK(context, table.TryIntern(StringView("cannot-allocate"), retry));
        NOVA_CHECK(context, retry.View() == StringView("cannot-allocate"));
        NOVA_CHECK(context, table.Count() == 25);

        // Clear() must rotate generation so pre-Clear StringName handles never alias post-Clear entries.
        const StringName beforeClear = names[0];
        const uint32_t genBeforeClear = table.Generation();
        NOVA_CHECK(context, beforeClear.Index() == 1 && beforeClear.TableGeneration() == genBeforeClear);
        table.Clear();
        NOVA_CHECK(context, table.Count() == 0 && table.Generation() != genBeforeClear);
        NOVA_CHECK(context, beforeClear.View().IsEmpty() && beforeClear.Hash() == 0);
        StringName afterClearDifferent;
        NOVA_CHECK(context, table.TryIntern(StringView("replacement"), afterClearDifferent));
        NOVA_CHECK(context, afterClearDifferent.Index() == 1);
        NOVA_CHECK(context, afterClearDifferent != beforeClear);
        NOVA_CHECK(context, afterClearDifferent.View() == StringView("replacement"));
        NOVA_CHECK(context, beforeClear.View().IsEmpty() && beforeClear.Hash() == 0);
        collisionAllocator.FailNext();
        StringName preservedOut = afterClearDifferent;
        NOVA_CHECK(context, !table.TryIntern(StringView("oom-preserve"), preservedOut));
        NOVA_CHECK(context, preservedOut == afterClearDifferent);
        collisionAllocator.AllowAll();
    }
    NOVA_CHECK(context, collisionAllocator.ActiveBlocks() == 0 && collisionAllocator.ActiveBytes() == 0);

    // Bucket growth succeeds (8 -> 16) followed by byte allocation failure:
    // grown free bucket capacity may be retained, entry MUST NOT be published, old names & outName stay intact.
    TestAllocator growOomAlloc;
    {
        StringInternTable table(growOomAlloc.Context());
        const char* seedWords[6] = {"n0", "n1", "n2", "n3", "n4", "n5"};
        StringName seedNames[6];
        for (int i = 0; i < 6; ++i) {
            NOVA_CHECK(context, table.TryIntern(StringView(seedWords[i]), seedNames[i]));
        }
        NOVA_CHECK(context, table.Count() == 6 && table.BucketCount() == 8);
        const uint32_t genBefore = table.Generation();
        // 7th intern triggers GrowBuckets(16) (attempt +1, succeeds), entry array already has cap 8,
        // then bytes allocation (attempt +2) fails!
        growOomAlloc.FailOnAttempt(growOomAlloc.Attempts() + 2);
        StringName outSentinel = seedNames[0];
        NOVA_CHECK(context, !table.TryIntern(StringView("n6_after_grow"), outSentinel));
        growOomAlloc.AllowAll();
        NOVA_CHECK(context, outSentinel == seedNames[0]);
        NOVA_CHECK(context, table.Count() == 6 && table.BucketCount() == 16 && table.Generation() == genBefore);
        NOVA_CHECK(context, !table.Find(StringView("n6_after_grow")).IsValid());
        for (int i = 0; i < 6; ++i) {
            NOVA_CHECK(context, table.Find(StringView(seedWords[i])) == seedNames[i] &&
                                    seedNames[i].View() == StringView(seedWords[i]));
        }
        // Retry succeeds reusing grown bucket table (1 byte allocation only, no bucket realloc).
        const uint64_t attemptsBeforeRetry = growOomAlloc.Attempts();
        StringName n6;
        NOVA_CHECK(context, table.TryIntern(StringView("n6_after_grow"), n6));
        NOVA_CHECK(context, growOomAlloc.Attempts() == attemptsBeforeRetry + 1);
        NOVA_CHECK(context, table.Count() == 7 && table.BucketCount() == 16 && n6.Index() == 7 &&
                                n6.View() == StringView("n6_after_grow"));

        // R7 StringInternTable hardening: empty string StringView() vs StringView("") identity & hash stability,
        // Release() followed by reuse invalidating pre-Release handles, and GrowEntries OOM rollback.
        StringName emptyNull;
        StringName emptyLit;
        NOVA_CHECK(context, table.TryIntern(StringView(), emptyNull));
        NOVA_CHECK(context, table.TryIntern(StringView(""), emptyLit));
        NOVA_CHECK(context, emptyNull == emptyLit && emptyNull.IsValid() && emptyNull.View().IsEmpty());
        NOVA_CHECK(context, emptyNull.Hash() == (Fnv1a64(nullptr, 0) ^ StringInternTable::kDefaultSeed));
        NOVA_CHECK(context, table.Find(StringView()) == emptyNull && table.Find(StringView("")) == emptyNull);

        table.Release();
        NOVA_CHECK(context, table.Count() == 0 && table.BucketCount() == 0);
        NOVA_CHECK(context, emptyNull.View().IsEmpty() && emptyNull.Hash() == 0);
        // Fail GrowEntries (2nd alloc after GrowBuckets succeeds) on empty table, then retry cleanly.
        growOomAlloc.FailOnAttempt(growOomAlloc.Attempts() + 2);
        StringName reborn = emptyNull;
        NOVA_CHECK(context, !table.TryIntern(StringView("reborn"), reborn) && reborn == emptyNull);
        growOomAlloc.AllowAll();
        NOVA_CHECK(context, table.Count() == 0 && !table.Find(StringView("reborn")).IsValid());
        NOVA_CHECK(context, table.TryIntern(StringView("reborn"), reborn));
        NOVA_CHECK(context, reborn.IsValid() && reborn != emptyNull && reborn.View() == StringView("reborn"));
    }
    NOVA_CHECK(context, growOomAlloc.ActiveBlocks() == 0 && growOomAlloc.ActiveBytes() == 0);
}

void StringReserveAndHashKeys(TestContext& context) {
    // 1. String::Reserve() exact sizing, no-op shrink/equal, OOM rollback, overflow, zero-alloc append.
    TestAllocator allocator;
    {
        String invalid;
        NOVA_CHECK(context, invalid.Reserve(0));
        NOVA_CHECK(context, !invalid.Reserve(16) && invalid.Capacity() == 0);

        String s(allocator.Context());
        NOVA_CHECK(context, s.Reserve(0) && s.Capacity() == 0);
        NOVA_CHECK(context, s.Reserve(64));
        NOVA_CHECK(context, s.Capacity() == 64 && s.IsEmpty() && s.StorageGeneration() == 1);
        NOVA_CHECK(context, s.TryCStr() != nullptr && strcmp(s.TryCStr(), "") == 0);

        // Smaller/equal Reserve is a zero-alloc no-op.
        const uint64_t attemptsBefore = allocator.Attempts();
        const char* dataBefore = s.Data();
        NOVA_CHECK(context, s.Reserve(32) && s.Reserve(64));
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore && s.Data() == dataBefore &&
                                s.Capacity() == 64 && s.StorageGeneration() == 1);

        // Appends within reserved capacity require zero allocations.
        NOVA_CHECK(context, s.TryAssign(StringView("hello")));
        NOVA_CHECK(context, s.TryAppend(StringView(" world")));
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore && s.View() == StringView("hello world"));

        // Overflow (SIZE_MAX) rejected with 0 alloc attempts and state preserved.
        NOVA_CHECK(context, !s.Reserve(static_cast<size_t>(-1)));
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore && s.View() == StringView("hello world") &&
                                s.Capacity() == 64);

        // OOM during Reserve preserves content, pointer, capacity, and generation.
        allocator.FailNext();
        NOVA_CHECK(context, !s.Reserve(256));
        allocator.AllowAll();
        NOVA_CHECK(context, s.View() == StringView("hello world") && s.Data() == dataBefore &&
                                s.Capacity() == 64 && s.StorageGeneration() == 1);

        // Growth Reserve preserves existing content + NUL terminator.
        NOVA_CHECK(context, s.Reserve(128));
        NOVA_CHECK(context, s.Capacity() == 128 && s.StorageGeneration() == 2 &&
                                s.View() == StringView("hello world") && strcmp(s.TryCStr(), "hello world") == 0);

        // Equality operators on String.
        String same(allocator.Context());
        String diff(allocator.Context());
        NOVA_CHECK(context, same.TryAssign(StringView("hello world")));
        NOVA_CHECK(context, diff.TryAssign(StringView("hello other")));
        NOVA_CHECK(context, s == same && !(s != same));
        NOVA_CHECK(context, s != diff && !(s == diff));
        NOVA_CHECK(context, s == StringView("hello world") && s != StringView("hello"));
        NOVA_CHECK(context, HashKey(s) == HashKey(StringView("hello world")));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);

    // 2. FlatHashMap<String, int> (move-only String keys, rehash, embedded NUL, UTF-8).
    {
        using StrIntMap = FlatHashMap<String, int>;
        StrIntMap map(allocator.Context());
        const char* keys[] = {"alpha", "beta", "gamma", "delta", "\xE4\xB8\xAD\xE6\x96\x87", "k0", "k1", "k2", "k3", "k4"};
        for (int i = 0; i < 10; ++i) {
            String key(allocator.Context());
            NOVA_CHECK(context, key.TryAssign(StringView(keys[i])));
            NOVA_CHECK(context, map.TryInsert(std::move(key), i * 10 + 1) == StrIntMap::MapStatus::Ok);
        }
        String nulKey(allocator.Context());
        NOVA_CHECK(context, nulKey.TryAssign(StringView("a\0b", 3)));
        NOVA_CHECK(context, map.TryInsert(std::move(nulKey), 999) == StrIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 11);

        for (int i = 0; i < 10; ++i) {
            String lookup(allocator.Context());
            NOVA_CHECK(context, lookup.TryAssign(StringView(keys[i])));
            const int* found = map.Find(lookup);
            NOVA_CHECK(context, found != nullptr && *found == i * 10 + 1);
        }
        String nulLookup(allocator.Context());
        NOVA_CHECK(context, nulLookup.TryAssign(StringView("a\0b", 3)));
        const int* nulVal = map.Find(nulLookup);
        NOVA_CHECK(context, nulVal != nullptr && *nulVal == 999);
        int removed = 0;
        NOVA_CHECK(context, map.TryRemove(nulLookup, &removed) && removed == 999);
        NOVA_CHECK(context, map.Find(nulLookup) == nullptr && map.Size() == 10);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);

    // 3. FlatHashMap<StringName, int> including cross-table isolation and hash collisions.
    {
        StringInternTable tableA(allocator.Context());
        StringInternTable tableB(allocator.Context());
        StringInternTable collidingTable(allocator.Context(), &ConstantCollisionHash, nullptr, 77);
        using NameIntMap = FlatHashMap<StringName, int>;
        NameIntMap map(allocator.Context());

        StringName aHello;
        StringName bHello;
        StringName aWorld;
        StringName cOne;
        StringName cTwo;
        NOVA_CHECK(context, tableA.TryIntern(StringView("hello"), aHello));
        NOVA_CHECK(context, tableB.TryIntern(StringView("hello"), bHello));
        NOVA_CHECK(context, tableA.TryIntern(StringView("world"), aWorld));
        NOVA_CHECK(context, collidingTable.TryIntern(StringView("one"), cOne));
        NOVA_CHECK(context, collidingTable.TryIntern(StringView("two"), cTwo));

        NOVA_CHECK(context, map.TryInsert(aHello, 10) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(bHello, 20) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(aWorld, 30) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(cOne, 40) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(cTwo, 50) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(StringName(), 60) == NameIntMap::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 6);

        NOVA_CHECK(context, map.Find(aHello) != nullptr && *map.Find(aHello) == 10);
        NOVA_CHECK(context, map.Find(bHello) != nullptr && *map.Find(bHello) == 20);
        NOVA_CHECK(context, map.Find(aWorld) != nullptr && *map.Find(aWorld) == 30);
        NOVA_CHECK(context, map.Find(cOne) != nullptr && *map.Find(cOne) == 40);
        NOVA_CHECK(context, map.Find(cTwo) != nullptr && *map.Find(cTwo) == 50);
        NOVA_CHECK(context, map.Find(StringName()) != nullptr && *map.Find(StringName()) == 60);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
}

void StringNameDanglingTableSafety(TestContext& context) {
    // Explicit negative UAF regression: StringName outlives a heap-allocated,
    // destroyed & freed StringInternTable. View() and Hash() MUST NOT dereference
    // the freed table and must safely return empty / 0 under ASan.
    TestAllocator allocator;
    StringName danglingHeapName;
    {
        void* raw = malloc(sizeof(StringInternTable));
        NOVA_CHECK(context, raw != nullptr);
        if (raw != nullptr) {
            StringInternTable* heapTable = ::new (raw) StringInternTable(allocator.Context());
            NOVA_CHECK(context, heapTable->TryIntern(StringView("dangling_heap_key"), danglingHeapName));
            NOVA_CHECK(context, danglingHeapName.IsValid());
            NOVA_CHECK(context, danglingHeapName.View() == StringView("dangling_heap_key"));
            NOVA_CHECK(context, danglingHeapName.Hash() != 0);
            heapTable->~StringInternTable();
            free(raw);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
    // Table is destroyed and freed -- View() and Hash() must be safe and return empty / 0.
    NOVA_CHECK(context, danglingHeapName.View().IsEmpty());
    NOVA_CHECK(context, danglingHeapName.Hash() == 0);
    NOVA_CHECK(context, HashKey(danglingHeapName) == 0);

    // Same-address placement-new ABA reuse: stale name must return empty / 0 both
    // while storage is dead and after a new table is constructed at the exact same address.
    alignas(StringInternTable) unsigned char storage[sizeof(StringInternTable)];
    StringName firstName;
    {
        StringInternTable* first = ::new (static_cast<void*>(storage)) StringInternTable(allocator.Context());
        NOVA_CHECK(context, first->TryIntern(StringView("aba_first"), firstName));
        NOVA_CHECK(context, firstName.View() == StringView("aba_first"));
        first->~StringInternTable();
    }
    NOVA_CHECK(context, firstName.View().IsEmpty() && firstName.Hash() == 0);
    {
        StringInternTable* second = ::new (static_cast<void*>(storage)) StringInternTable(allocator.Context());
        StringName secondName;
        NOVA_CHECK(context, second->TryIntern(StringView("aba_second"), secondName));
        NOVA_CHECK(context, firstName.View().IsEmpty() && firstName.Hash() == 0);
        NOVA_CHECK(context, secondName.View() == StringView("aba_second"));
        NOVA_CHECK(context, secondName != firstName);
        second->~StringInternTable();
    }
    NOVA_CHECK(context, firstName.View().IsEmpty() && firstName.Hash() == 0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
}

} // namespace

void RunTextTests(TestContext& context) {
    RunCase(context, "TEXT-01 UTF-8 CJK/non-BMP validation and round-trip", Utf8ValidationRoundTrip);
    RunCase(context, "TEXT-01 truncated and invalid UTF-8 offsets", Utf8RejectionsReportOffsets);
    RunCase(context, "TEXT-02 StringView and owning String/embedded NUL", StringViewAndStringOwning);
    RunCase(context, "TEXT-03/04 intern table collisions, instance scope and teardown", StringInternInstanceScoped);
    RunCase(context, "TEXT-05 String::Reserve and String/StringName FlatHashMap keys", StringReserveAndHashKeys);
    RunCase(context, "TEXT-06 StringName::View/Hash dangling table safety", StringNameDanglingTableSafety);
}

} // namespace nova::test
