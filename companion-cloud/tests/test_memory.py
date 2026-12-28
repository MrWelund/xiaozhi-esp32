from companion_cloud.memory import MemoryStore


def test_memory_is_persistent_and_isolated_by_device(tmp_path):
    database = str(tmp_path / "memory.sqlite3")
    first = MemoryStore(database)
    assert first.store_message("aa:bb:cc:dd:ee:ff", "user", "Меня зовут Алексей.", "event-1")
    assert first.store_message("aa:bb:cc:dd:ee:ff", "assistant", "Приятно познакомиться!", "event-2")
    assert first.store_message("11:22:33:44:55:66", "user", "Другой владелец.", "event-3")

    # A new store instance simulates a service restart.
    restarted = MemoryStore(database)
    context = restarted.build_context("AA:BB:CC:DD:EE:FF")
    assert "Меня зовут Алексей." in context
    assert "Приятно познакомиться!" in context
    assert "Другой владелец." not in context


def test_duplicate_realtime_events_are_not_saved_twice(tmp_path):
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    assert store.store_message("AA:BB", "user", "Привет", "event-1")
    assert not store.store_message("aa:bb", "user", "Привет", "event-1")
    assert store.count_messages("AA:BB") == 1


def test_memory_is_cleared_per_device(tmp_path):
    store = MemoryStore(str(tmp_path / "memory.sqlite3"))
    store.store_message("AA:BB", "user", "Личная заметка", "event-1")
    store.store_message("11:22", "user", "Оставить", "event-2")
    assert store.forget_device("aa:bb") == 1
    assert store.count_messages("AA:BB") == 0
    assert store.count_messages("11:22") == 1


def test_memory_can_be_disabled(tmp_path):
    store = MemoryStore(str(tmp_path / "disabled.sqlite3"), enabled=False)
    assert not store.store_message("AA:BB", "user", "Не сохранять", "event-1")
    assert store.build_context("AA:BB") == ""
    assert store.count_messages("AA:BB") == 0
