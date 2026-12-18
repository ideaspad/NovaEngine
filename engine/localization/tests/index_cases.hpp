#pragma once

void TestC13Index(AllocatorContext allocator) {
    // These distinct strings collide on all 32 bits used by the index.
    NOVA_CHECK(static_cast<uint32_t>(Fnv1a64("hud.10ed7f2")) ==
               static_cast<uint32_t>(Fnv1a64("hud.1tguhm1")));
    auto table = NOVA_GET(StringTable::ParseCsv(allocator, "hud.10ed7f2,A\nhud.1tguhm1,B\n"
                                                         "界面.金币,C\né,D\ne\xcc\x81,E\n"));
    NOVA_TEXT(table.Find("hud.10ed7f2")->text.View(), "A");
    NOVA_TEXT(table.Find("hud.1tguhm1")->text.View(), "B");
    NOVA_TEXT(table.Find("界面.金币")->text.View(), "C");
    NOVA_TEXT(table.Find("é")->text.View(), "D");
    NOVA_TEXT(table.Find("e\xcc\x81")->text.View(), "E");
    NOVA_CHECK(table.Find("界面") == nullptr && table.Find("") == nullptr);

    TableDiagnostic detail;
    auto duplicate = StringTable::ParseDetailed(allocator, "{\"界\":\"1\",\n\"\\u754c\":\"2\"}",
                                                StringTableFormat::Json, detail);
    NOVA_CHECK(duplicate.Code() == ErrorCode::DuplicateKey && detail.line == 2);
    NOVA_TEXT(detail.key, "界");
    NOVA_TEXT(duplicate.GetError().sourceTag, "StringTable.Json");
    NOVA_CHECK(StringTable::ParseJson(allocator, R"({"entries":[{"key":"x","key":"y","text":"z"}]})")
                   .Code() == ErrorCode::DuplicateKey);
    auto invalidArg = StringTable::ParseDetailed(allocator, "key,text,args\n分数,hi,v:bad\n",
                                                StringTableFormat::Csv, detail);
    NOVA_CHECK(invalidArg.Code() == ErrorCode::InvalidArgument && detail.line == 2);
    NOVA_TEXT(detail.key, "分数");
    NOVA_TEXT(invalidArg.GetError().sourceTag, "StringTable.CSV");
    NOVA_CHECK(table.Load("{}", static_cast<StringTableFormat>(99)).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(table.Generation() == 1 && table.Size() == 5);
    NOVA_TEXT(table.Find("hud.1tguhm1")->text.View(), "B");

    String csv(allocator);
    for (unsigned i = 0; i < StringTable::kMaxEntries; ++i) {
        char row[32]{};
        NOVA_CHECK(snprintf(row, sizeof(row), "k%u,value\n", i) > 0 && csv.TryAppend(row));
    }
    NOVA_OK(table.LoadCsv(csv.View()));
    NOVA_CHECK(table.Size() == StringTable::kMaxEntries && table.EntryAt(table.Size()) == nullptr);
    for (size_t i = 0; i < table.Size(); ++i) {
        NOVA_CHECK(table.Find(table.EntryAt(i)->key.View()) == table.EntryAt(i));
    }
    NOVA_CHECK(csv.TryAppend("溢出,value\n"));
    auto overflow = StringTable::ParseDetailed(allocator, csv.View(), StringTableFormat::Csv, detail);
    NOVA_CHECK(overflow.Code() == ErrorCode::OutOfCapacity && detail.line == StringTable::kMaxEntries + 1);
    NOVA_TEXT(detail.key, "溢出");
    NOVA_CHECK(table.LoadCsv(csv.View()).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(table.Generation() == 2 && table.Find("溢出") == nullptr);
    NOVA_TEXT(table.Find("k127")->text.View(), "value");
    NOVA_TEXT(table.Find("k256")->text.View(), "value");
    NOVA_TEXT(table.Find("k4095")->text.View(), "value");

    String key(allocator);
    for (unsigned i = 0; i < StringTable::kMaxKeyBytes / 3; ++i) {
        NOVA_CHECK(key.TryAppend("字"));
    }
    String boundary(allocator);
    NOVA_CHECK(boundary.TryAppend(key.View()) && boundary.TryAppend(",\n"));
    NOVA_OK(table.LoadCsv(boundary.View()));
    NOVA_CHECK(table.Find(key.View()) && table.Find(key.View())->text.IsEmpty());
    NOVA_CHECK(boundary.TryAppend(key.View()) && boundary.TryAppend("x,outside\n"));
    NOVA_CHECK(table.LoadCsv(boundary.View()).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(table.Generation() == 3 && table.Find(key.View()) != nullptr);
    printf("C13 index collision=resolved capacity=%u maxKeyBytes=%u reload=preserved\n",
           StringTable::kMaxEntries, StringTable::kMaxKeyBytes);
    Pass("C13-index");
}
