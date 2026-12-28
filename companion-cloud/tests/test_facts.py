from companion_cloud.memory import MemoryStore


def test_remember_fact_updates_and_deduplicates_for_one_device(tmp_path):
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    assert store.remember_fact("AA:BB", "preference", "Prefers concise spoken answers.", "tool-1")
    assert store.remember_fact("aa:bb", "preference", "Prefers concise spoken answers.", "tool-2")
    assert store.count_facts("AA:BB") == 1
    assert store.search_facts("AA:BB", "spoken answers") == [
        {
            "id": 1,
            "category": "preference",
            "fact": "Prefers concise spoken answers.",
        }
    ]


def test_memory_rejects_secrets_and_unsupported_categories(tmp_path):
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    assert not store.remember_fact("AA:BB", "health", "A sensitive item", "tool-1")
    assert not store.remember_fact("AA:BB", "other", "password=secret-value", "tool-2")
    assert store.count_facts("AA:BB") == 0


def test_facts_are_included_in_context_and_isolated_by_device(tmp_path):
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    store.remember_fact("AA:BB", "project", "NOSTROMO uses a round GC9A01 display.", "tool-1")
    store.remember_fact("11:22", "interest", "Likes astronomy.", "tool-2")
    context = store.build_context("AA:BB")
    assert "NOSTROMO uses a round GC9A01 display." in context
    assert "Likes astronomy." not in context
