#include "data/CodingBoardSerializer.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectMigrator.hpp"
#include "data/StatePresetStore.hpp"
#include "data/XmlInterchange.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace replaylark::tests {

namespace {

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::wstring& prefix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() / (prefix + L"_" + std::to_wstring(stamp));
        std::filesystem::create_directories(path_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::filesystem::path workspaceAssetsDir() {
    return std::filesystem::current_path() / L"assets";
}

} // namespace

TEST(ProjectDatabaseTest, IdempotentMigrationAndMandatoryPragmas) {
    ScopedTempDir tmp(L"replaylark_gtest_mig");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp.path()).ok());

    auto jm = db.queryJournalMode();
    ASSERT_TRUE(jm.ok());
    EXPECT_EQ(jm.value(), "wal");

    auto fk = db.queryForeignKeysEnabled();
    ASSERT_TRUE(fk.ok());
    EXPECT_EQ(fk.value(), 1);

    auto sv1 = db.querySchemaVersion();
    ASSERT_TRUE(sv1.ok());
    EXPECT_EQ(sv1.value(), 1);

    // Run migration a second time to verify idempotency.
    auto mig2 = ProjectMigrator::migrate(db.connection());
    ASSERT_TRUE(mig2.ok());
    EXPECT_EQ(mig2.value(), 1);

    auto sv2 = db.querySchemaVersion();
    ASSERT_TRUE(sv2.ok());
    EXPECT_EQ(sv2.value(), 1);

    db.close();
}

TEST(ProjectDatabaseTest, ProTactical50ClipsTrimFlagsAndQueries) {
    ScopedTempDir tmp(L"replaylark_gtest_clips");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp.path()).ok());
    ASSERT_TRUE(db.createProject("p1", "Test Match").ok());

    MediaAssetRow media;
    media.id = "m1";
    media.display_name = "Half 1";
    media.relative_path = "./media/half1.mp4";
    media.container_format = "mp4";
    media.video_codec = "h264";
    media.width = 1920;
    media.height = 1080;
    media.fps_num = 30;
    media.fps_den = 1;
    media.duration_ms = 2700000;
    media.file_size_bytes = 50000000;
    ASSERT_TRUE(db.insertMediaAsset(media).ok());

    const auto pro_tactical =
        workspaceAssetsDir() / L"templates" / L"coding_boards" / L"Pro_Tactical.json";
    auto board_res = CodingBoardSerializer::importIntoDatabase(pro_tactical, db, true);
    ASSERT_TRUE(board_res.ok());

    auto active = db.loadActiveBoard();
    ASSERT_TRUE(active.ok());
    ASSERT_TRUE(active.value().has_value());
    ASSERT_FALSE(active.value()->buttons.empty());

    const auto& buttons = active.value()->buttons;
    for (int i = 0; i < 50; ++i) {
        const auto& btn = buttons[static_cast<size_t>(i) % buttons.size()];
        TaggedClipRow clip;
        clip.id = "clip_" + std::to_string(i + 1);
        clip.media_id = media.id;
        clip.board_id = active.value()->id;
        clip.button_id = btn.id;
        clip.category_id = btn.category_id;
        clip.event_code = btn.event_id;
        clip.label = btn.label;
        clip.start_ms = static_cast<int64_t>((50 - i) * 5000);
        clip.end_ms = clip.start_ms + 7000;
        clip.team_name = (i % 2 == 0) ? "Home" : "Away";
        clip.player_label = "#" + std::to_string((i % 11) + 1);
        clip.color_hex = btn.category_color;
        ASSERT_TRUE(db.insertClip(clip).ok());
    }

    ASSERT_TRUE(db.updateClipTrim("clip_1", 1111, 9999).ok());
    ASSERT_TRUE(db.updateClipFlag("clip_1", "positive", true).ok());
    ASSERT_TRUE(db.updateClipFlag("clip_1", "negative", false).ok());
    ASSERT_TRUE(db.updateClipSortOrder("clip_1", 3).ok());

    auto by_time = db.queryClipsByTime(media.id);
    ASSERT_TRUE(by_time.ok());
    ASSERT_EQ(by_time.value().size(), 50u);
    for (size_t i = 1; i < by_time.value().size(); ++i) {
        EXPECT_LE(by_time.value()[i - 1].start_ms, by_time.value()[i].start_ms);
    }

    const auto& first = by_time.value()[0];
    EXPECT_EQ(first.id, "clip_1");
    EXPECT_EQ(first.start_ms, 1111);
    EXPECT_EQ(first.end_ms, 9999);
    const auto q = nlohmann::json::parse(first.qualifiers_json);
    EXPECT_TRUE(q["flags"]["positive"].get<bool>());
    EXPECT_FALSE(q["flags"]["negative"].get<bool>());
    EXPECT_EQ(q["sort_order"].get<int>(), 3);

    auto by_group = db.queryClipsByGroup(media.id);
    ASSERT_TRUE(by_group.ok());
    ASSERT_EQ(by_group.value().size(), 50u);
    for (size_t i = 1; i < by_group.value().size(); ++i) {
        EXPECT_LE(by_group.value()[i - 1].category_id, by_group.value()[i].category_id);
    }

    // Verify cascade delete removes clips when media_asset is deleted.
    ASSERT_TRUE(db.deleteMediaAsset(media.id).ok());
    auto after_del = db.queryClipsByTime(media.id);
    ASSERT_TRUE(after_del.ok());
    EXPECT_TRUE(after_del.value().empty());

    db.close();
}

TEST(StatePresetStoreTest, SaveLoadDefaultAndDeleteRoundTrip) {
    ScopedTempDir tmp(L"replaylark_gtest_states");
    const auto defaults_path =
        workspaceAssetsDir() / L"templates" / L"drawing_states" / L"Default_States.json";
    const auto user_path = tmp.path() / L"user_states.json";

    StatePresetStore store;
    ASSERT_TRUE(store.initialize(defaults_path, user_path).ok());

    GraphicStatePreset preset;
    preset.preset_id = "counter_arrow";
    preset.name = "Counter Attack Arrow";
    preset.object_type = "arrow_path";
    preset.style = {{"stroke_color", "#FFD166"}, {"stroke_width", 5.0}};
    ASSERT_TRUE(store.saveState(preset).ok());
    ASSERT_TRUE(store.setDefaultState("player_ring", {{"stroke_color", "#00E5FF"}}).ok());

    StatePresetStore reloaded;
    ASSERT_TRUE(reloaded.initialize(defaults_path, user_path).ok());

    auto loaded = reloaded.loadState("counter_arrow");
    ASSERT_TRUE(loaded.ok());
    ASSERT_TRUE(loaded.value().has_value());
    EXPECT_EQ(loaded.value()->name, "Counter Attack Arrow");
    EXPECT_EQ(loaded.value()->style["stroke_color"], "#FFD166");

    auto def_ring = reloaded.getDefaultState("player_ring");
    ASSERT_TRUE(def_ring.ok());
    EXPECT_EQ(def_ring.value()["stroke_color"], "#00E5FF");

    auto del_res = reloaded.deleteState("counter_arrow");
    ASSERT_TRUE(del_res.ok());
    EXPECT_TRUE(del_res.value());

    auto after_del = reloaded.loadState("counter_arrow");
    ASSERT_TRUE(after_del.ok());
    EXPECT_FALSE(after_del.value().has_value());
}

TEST(XmlInterchangeTest, SportscodeXmlAndCsvSpecialCharRoundTrip) {
    ScopedTempDir tmp(L"replaylark_gtest_xml");

    std::vector<TaggedClipRow> clips;
    TaggedClipRow c1;
    c1.id = "101";
    c1.category_id = "Attacking";
    c1.event_code = "Shot & Goal";
    c1.label = "Shot <Box> \"Top\"";
    c1.start_ms = 124500;
    c1.end_ms = 134750;
    c1.team_name = "Home & Co";
    c1.player_label = "#9 \"Striker\"";
    c1.notes = "Cutback <right> & finish \"cleanly\"";
    c1.color_hex = "#331D8A";
    clips.push_back(c1);

    TaggedClipRow c2;
    c2.id = "102";
    c2.category_id = "Defending";
    c2.event_code = "Pressing";
    c2.label = "Pressing";
    c2.start_ms = 200125;
    c2.end_ms = 212000;
    c2.team_name = "Away";
    c2.player_label = "#6";
    c2.notes = "Line, with, commas and \"quotes\"";
    c2.color_hex = "#E05252";
    clips.push_back(c2);

    const auto xml_path = tmp.path() / L"sportscode.xml";
    ASSERT_TRUE(XmlInterchange::exportSportscodeXml(clips, xml_path).ok());

    auto imported = XmlInterchange::importSportscodeXml(xml_path);
    ASSERT_TRUE(imported.ok());
    ASSERT_EQ(imported.value().size(), 2u);

    EXPECT_EQ(imported.value()[0].id, c1.id);
    EXPECT_EQ(imported.value()[0].start_ms, c1.start_ms);
    EXPECT_EQ(imported.value()[0].end_ms, c1.end_ms);
    EXPECT_EQ(imported.value()[0].event_code, c1.event_code);
    EXPECT_EQ(imported.value()[0].label, c1.label);
    EXPECT_EQ(imported.value()[0].category_id, c1.category_id);
    EXPECT_EQ(imported.value()[0].team_name, c1.team_name);
    EXPECT_EQ(imported.value()[0].player_label, c1.player_label);
    EXPECT_EQ(imported.value()[0].notes, c1.notes);
    EXPECT_EQ(imported.value()[0].color_hex, "#331D8A");

    EXPECT_EQ(imported.value()[1].id, c2.id);
    EXPECT_EQ(imported.value()[1].start_ms, c2.start_ms);
    EXPECT_EQ(imported.value()[1].end_ms, c2.end_ms);
    EXPECT_EQ(imported.value()[1].notes, c2.notes);

    const auto csv_path = tmp.path() / L"clips.csv";
    ASSERT_TRUE(XmlInterchange::exportClipsCsv(clips, csv_path).ok());
    EXPECT_TRUE(std::filesystem::exists(csv_path));
}

} // namespace replaylark::tests
