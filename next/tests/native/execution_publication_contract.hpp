#pragma once
#include "games/wvd/tasks/execution_publication.hpp"
#include "storage/run_store.hpp"
#include "games/wvd/vision/native_recognizers.hpp"
#include "games/wvd/vision/chest_probes.hpp"
#include "recognition/service.hpp"
#include "platform/execution_timing.hpp"
#include "games/wvd/tasks/run_builder.hpp"
#include "games/wvd/navigation/dungeon_entry.hpp"
#include "games/wvd/recovery/boot.hpp"
#include "games/wvd/state.hpp"
#include "storage/legacy_import.hpp"
#include "games/wvd/tasks/locale_assets.hpp"
#include "games/wvd/tasks/native_program.hpp"
#include "games/wvd/tasks/quest_catalog.hpp"
#include <opencv2/imgcodecs.hpp>

namespace execution_publication_contract {
using J = nlohmann::json;
namespace fs = std::filesystem;
inline void need(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F action, const std::string &prefix) {
    try { action(); } catch (const std::exception &e) {
        if (std::string(e.what()).starts_with(prefix)) return;
        throw;
    }
    throw std::runtime_error("EXPECTED_CACHE_REJECTION:" + prefix);
}
inline void write(const fs::path &path, const J &json) {
    wvd::platform::atomic_write(path, json.dump(), fs::exists(path));
}
inline std::pair<std::size_t, std::uint64_t> size(const fs::path &root) {
    std::pair<std::size_t, std::uint64_t> total{};
    for (const auto &entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file()) { ++total.first; total.second += entry.file_size(); }
    return total;
}
inline std::array<DWORD, 3> file_id(const fs::path &path) {
    const auto handle = CreateFileW(wvd::platform::extended_path(path).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    need(handle != INVALID_HANDLE_VALUE, "SLOT_TEST_FILE_ID_OPEN_FAILED");
    BY_HANDLE_FILE_INFORMATION info{};
    const auto ok = GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    need(ok != FALSE, "SLOT_TEST_FILE_ID_FAILED");
    return {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
}
inline J business() {
    J facts = J::object();
    for (const char *pointer : {"/inn_payment_pending", "/karma_pending", "/bounty_report_pending",
        "/special_dialogue_pending", "/manual_separation/transfer_pending", "/featured_visit/pending",
        "/golden_chest/leap_pending", "/sandman/leap_pending", "/gold_income/pending", "/bull_cave/leap_pending",
        "/steel_trial/pending", "/repel_forces/pending", "/bounty_cycle/transfer_pending", "/fishing/casting_pending",
        "/fordraig/pending", "/cave_of_separation/pending", "/fishing/reward_pending", "/fishing/transfer_pending"})
        facts[J::json_pointer(pointer)] = false;
    return facts;
}
inline int snow(const fs::path &root, const fs::path &image) {
    using namespace wvd;
    using Slot = games::tasks::ExecutionPublication;
    using C = games::tasks::PipelineCompiler;
    need(!fs::exists(root), "FRESH_SNOW_ROOT_REQUIRED");
    const auto data = root / "data";
    fs::create_directories(data);
    fs::create_directories(root / "source/image");
    recognition::Bundle source{root / "source", "fixture", {}};
    cv::Mat hud(1600,900,CV_8UC3,cv::Scalar(11,15,21));
    for (std::string name : {"dungFlag","chest_auto"}) {
        const auto relative = "image/" + name + ".png";
        const auto path = source.root / relative;
        fs::copy_file(fs::path("packs/wvd") / relative,path);
        source.files.push_back({relative,platform::file_sha256(path)});
        const auto marker = cv::imread(path.string());
        marker.copyTo(hud(cv::Rect(name=="dungFlag" ? cv::Point(799,257) : cv::Point(811,340),marker.size())));
    }
    C compiler("navigation.dungeon_entry");
    compiler.check_policy("navigation", J::array());
    compiler.route("Entry", {"SelectFloor"});
    compiler.click("SelectFloor", C::image("dungFlag"), C::image("dungFlag"), C::image("chest_auto"), {"Terminal"});
    auto graph = compiler.finish();
    // Include the compiler's implicit input guards in the isolated fixture.
    for (const auto &asset : graph.images) {
        const auto relative = "image/" + asset + (asset.ends_with(".png") ? "" : ".png");
        const auto path = source.root / platform::path_from_utf8(relative);
        if (fs::exists(path)) continue;
        fs::create_directories(path.parent_path());
        fs::copy_file(fs::path("packs/wvd") / platform::path_from_utf8(relative),path);
        source.files.push_back({relative,platform::file_sha256(path)});
    }
    const Slot original(data, games::tasks::run_admission());
    auto publication = games::tasks::publish_native(graph, source, original.destination(),
        J::object(), J::object(), nullptr, {}, {}, {}, [&](const auto &rev){original.prepare(rev);});
    const auto revision = publication.program.revision;
    const J meta{{"engine_kind","wvd_native"},{"game_id","wvd"},{"device_id","device"},{"viewport","900x1600"},
                 {"request_id","first"},{"program_revision",revision}};
    storage::RunStore store(data/"runs","isolated",1,meta);
    original.bind(store.directory(),"first",revision);
    publication.ownership->accept();
    auto facts = business();
    facts["run_identity"]="isolated:1";
    for (auto key : {"pending_combat","pending_chest","healing_delivery_unknown","healing_active",
                     "chest_search_unknown","revival_pending","death_prompt_pending","lifecycle_recovery_active"})
        facts[key]=false;
    const std::string path = R"([{"native_node":"SelectFloor"}])";
    J tap{{"source_path",path},{"action_epoch",3},{"basis_epoch",2},{"basis_frame",6},{"attempts",1},
        {"captured_at_ns",10},{"submitted_at_ns",11},{"connection_generation",1},{"device_id","device"},
        {"instance_id","2"},{"instance_created_identity","created"},{"delivery_unknown",false},{"delivery_state","Sent"}};
    J exec{{"source_path",path},{"step_id","SelectFloor@await"},{"wait_state","input_result"},
        {"check_group","navigation"},{"phase","business"},{"active_event",nullptr},{"observation_recovery",nullptr}};
    exec["current_block"]="Entry";
    exec["last_selection"]={{"definition","Entry"},{"from","SelectFloor"},{"to","SelectFloor@await"},{"source_path",path}};
    const auto receipt = store.directory()/"result.json";
    bool stopped = false;
    auto save = [&](J pending) {
        exec["pending_inputs"]=pending;
        write(receipt,{{"business",facts},{"completed_business_units",0},{"run_id",1},{"state",stopped ? "UserStopped" : "Failed"},
            {"reason",stopped ? "STOP_REQUESTED" : "RECOGNITION_RESOURCE_PRESSURE"},{"unresolved_inputs",pending},{"execution",exec},
            {"quiescent",true},{"details_complete",true},{"result_saved",true},{"storage_error",""},{"secondary_errors",J::array()}});
    };
    devices::RawFrame raw;
    raw.device_id="device"; raw.viewport_id="900x1600"; raw.size={900,1600};
    raw.connection_generation=4; raw.instance_id="2"; raw.instance_created_identity="created";
    raw.backend="fixture"; raw.display_rotation=0; raw.foreground_application="jp.co.drecom.wizardry.daphne";
    int captures=0;
    bool stale=false;
    Slot slot(data,games::tasks::run_admission([&] {
        ++captures;
        raw.captured_at=raw.capture_finished_at=std::chrono::steady_clock::now();
        if (stale) raw.captured_at-=std::chrono::seconds(1);
        return raw;
    }));
    auto block = [&](const char *reason="RUN_REOBSERVATION_REQUIRED") { rejects([&]{slot.prepare(revision);},reason); };
    save(J::array({tap}));
    rejects([&]{original.prepare(revision);},"RUN_REOBSERVATION_REQUIRED");
    rejects([&]{slot.prepare(std::string(64,'a'));},"RUN_PREVIOUS_REVISION_MISMATCH");
    auto unknown=tap; unknown["delivery_unknown"]=true; save(J::array({unknown})); block("RUN_PREVIOUS_DELIVERY_UNKNOWN");
    save(J::array({tap,tap})); block("RUN_PREVIOUS_INPUT_PROTECTED");
    facts["inn_payment_pending"]=true; save(J::array({tap})); block("RUN_PREVIOUS_EFFECT_UNSETTLED"); facts["inn_payment_pending"]=false;
    exec["step_id"]="Other@await"; save(J::array({tap})); block("RUN_PREVIOUS_RECEIPT_INVALID"); exec["step_id"]="SelectFloor@await";
    save(J::array({tap}));
    need(captures==0,"INVALID_PRIOR_RECEIPT_REACHED_DEVICE");
    const auto hash=platform::file_sha256(receipt);
    raw.instance_created_identity="replaced"; block(); raw.instance_created_identity="created";
    raw.foreground_application="other"; block(); raw.foreground_application="jp.co.drecom.wizardry.daphne";
    stale=true; block(); stale=false;
    auto partial=hud.clone(); partial.rowRange(336,450).setTo(0);
    cv::imencode(".png",partial,raw.encoded); block();
    if (image.empty()) cv::imencode(".png",hud,raw.encoded);
    else {
        std::ifstream file(image,std::ios::binary);
        raw.encoded.assign(std::istreambuf_iterator<char>(file),{});
        need(!raw.encoded.empty(),"EMPTY_FRAME_FIXTURE");
    }
    slot.prepare(revision);
    need(platform::file_sha256(receipt)==hash,"FAILED_RECEIPT_CHANGED");
    stopped = true;
    facts["pending_combat"]=true; save(J::array({tap})); block("RUN_PREVIOUS_INPUT_PROTECTED");
    facts["pending_combat"]=false;
    save(J::array({tap}));
    const auto stopped_hash=platform::file_sha256(receipt);
    slot.prepare(revision);
    auto next=meta; next["request_id"]="second";
    storage::RunStore resumed(data/"runs","isolated",2,next);
    stale=true;
    rejects([&]{slot.bind(resumed.directory(),"second",revision);},"RUN_REOBSERVATION_REQUIRED");
    stale=false;
    auto undo = slot.bind(resumed.directory(),"second",revision);
    need(platform::file_sha256(receipt)==stopped_hash && captures==8,"OLD_RUN_MUTATED_OR_BIND_NOT_RECHECKED");
    undo();
    publication.bundle.lease.reset();
    publication.ownership.reset();
    graph.authoring["changed"] = true;
    auto replacement = games::tasks::publish_native(graph,source,slot.destination(),J::object(),J::object(),
        nullptr,{}, {}, {},[&](const auto &rev){slot.prepare(rev);});
    const auto newer = replacement.program.revision;
    need(newer!=revision, "REVISION_UNCHANGED");
    next["request_id"]="third"; next["program_revision"]=newer;
    storage::RunStore third(data/"runs","isolated",3,next);
    stale=true;
    rejects([&]{slot.bind(third.directory(),"third",newer);},"RUN_REOBSERVATION_REQUIRED");
    stale=false;
    auto rollback=slot.bind(third.directory(),"third",newer);
    rollback();
    save(J::array({unknown}));
    rejects([&]{slot.prepare(newer);},"EXECUTION_PUBLICATION_RUN_MISMATCH");
    save(J::array({tap}));
    slot.bind(third.directory(),"third",newer);
    replacement.ownership->accept();
    need(platform::file_sha256(receipt)==stopped_hash && captures==12,"REPLACEMENT_LOST_PROOF");
    std::cout << "PASS fresh dungeon HUD on same device, unchanged receipt, prepare and bind guards\n";
    return 0;
}
// Offline replay only. No device connection, publisher mutation or worker.
inline int recorded(const fs::path &root) {
    using namespace wvd;
    const auto read = [&](const char *name) { return J::parse(std::ifstream(root/name)); };
    const auto run=read("run.json"), result=read("result.json");
    const auto &tap=result.at("unresolved_inputs").at(0);
    auto lease=platform::BundleLease::open_publication(root/"bundle");
    const auto &revision=lease->revision();
    const auto admission = [&](const char *name, const J &receipt) {
        auto guard=games::tasks::run_admission([&] {
            devices::RawFrame frame;
            frame.device_id=tap.at("device_id"); frame.viewport_id="900x1600"; frame.size={900,1600};
            frame.instance_id=tap.at("instance_id"); frame.instance_created_identity=tap.at("instance_created_identity");
            frame.connection_generation=9; frame.foreground_application="jp.co.drecom.wizardry.daphne";
            frame.display_rotation=0; frame.backend="isolated";
            std::ifstream input(root/name, std::ios::binary);
            frame.encoded.assign(std::istreambuf_iterator<char>(input),{});
            need(!frame.encoded.empty(),"RECORDED_FRAME_MISSING");
            frame.captured_at=frame.capture_finished_at=std::chrono::steady_clock::now();
            return frame;
        });
        try { guard(run,receipt,root/"bundle",std::string(64,'f'),false); }
        catch (const std::exception &e) { throw std::runtime_error(std::string(e.what())+":"+name); }
    };
    rejects([&]{admission("smith.jpg",result);},"RUN_REOBSERVATION_REQUIRED");
    admission("city.png",result);
    admission("dungeon.png",result);
    auto timeout=result;
    timeout["state"]="Interrupted"; timeout["outcome_category"]="external_blocked";
    timeout["reason"]="NAVIGATION_PAGE_UNCONFIRMED";
    admission("dungeon.png",timeout);
    timeout["reason"]="party.low_willpower_manual_required";
    rejects([&]{admission("dungeon.png",timeout);},"RUN_PREVIOUS_INPUT_PROTECTED");
    auto title=result;
    auto &exec=title["execution"];
    const auto program=J::parse(lease->bytes("program/flow.json"));
    const auto &input=program.at("definitions").at("ReconnectBoot_Entry").at("steps").at("ReconnectBoot_Title");
    exec["source_path"]=input.at("source_path");
    exec["step_id"]=input.at("next").at(0);
    exec["current_block"]="ReconnectBoot_Entry";
    exec["check_group"]=input.at("check_group");
    exec["last_selection"]={{"definition",exec["current_block"]},{"from",input.at("id")},{"to",exec["step_id"]},{"source_path",exec["source_path"]}};
    exec["active_event"]={{"event_id","wvd-bound-device-restarted"},{"handler_entry",exec["step_id"]}};
    title["unresolved_inputs"][0]["source_path"]=exec["source_path"];
    exec["pending_inputs"]=title["unresolved_inputs"];
    games::tasks::run_admission()(run,title,root/"bundle",revision,false);
    exec["active_event"]["handler_entry"]="other";
    rejects([&]{games::tasks::run_admission()(run,title,root/"bundle",revision,false);},"RUN_PREVIOUS_INPUT_PROTECTED");
    recognition::Bundle bundle{lease->root(),revision,{}, {},lease};
    for (const auto &[name,hash]:lease->manifest()) bundle.files.push_back({name,hash});
    recognition::Service service(bundle, games::vision::native_handlers(J::object(),"zh-Hant"));
    contracts::FrameEnvelope frame;
    frame.identity.device_id="recorded"; frame.identity.game_id="wvd";
    frame.identity.pack_revision=revision; frame.identity.viewport_id="900x1600";
    frame.identity.generation=frame.identity.connection_generation=1;
    frame.identity.raw_size=frame.identity.recognition_size={900,1600};
    const auto load_frame = [&](const std::string &name) {
        const auto pixels=cv::imread((root/name).string());
        need(pixels.size()==cv::Size(900,1600),"INVALID_RECORDED_FRAME");
        ++frame.identity.frame_id;
        frame.identity.captured_at=frame.identity.capture_finished_at=std::chrono::steady_clock::now();
        frame.raw_bgr=std::make_shared<const std::vector<std::uint8_t>>(pixels.data,pixels.data+pixels.total()*3);
    };
    games::WvdQuestCatalog quests(J::parse(std::ifstream("packs/wvd/parameters/legacy-quests.json")));
    auto graph=games::navigation::enter_dungeon(games::WvdTaskPlan::parse(quests.at("DH-7f-auto"),"zh-Hant"));
    const auto catalogue=J::parse(std::ifstream("resources/authoring/semantic-assets.json"));
    auto startup=games::recovery::with_boot_recovery(graph,true);
    games::tasks::localize_task_assets(startup,catalogue,"zh-Hant");
    const auto boot=games::tasks::compile_native_program(startup,J::object(),revision);
    const auto &ready=std::get<workflow::Observe>(boot.definitions.at(boot.root_definition).steps.at("Boot_Ready").data).request;
    games::tasks::localize_task_assets(graph,catalogue,"zh-Hant");
    const auto entry=games::tasks::compile_native_program(graph,J::object(),revision);
    const auto &steps=entry.definitions.at(entry.root_definition).steps;
    const auto &floor_input=std::get<workflow::Input>(steps.at("Step1Found").data);
    const auto &post=std::get<workflow::AwaitResult>(steps.at("Step1Found@await").data).condition;
    const auto &menu=std::get<workflow::AwaitResult>(steps.at("Step0Fallback0Present@await").data).condition;
    auto profile=storage::LegacyConfigImporter(J::parse(std::ifstream("packs/wvd/parameters/legacy-config-fields.json")))
        .parse({{"GENERAL", J::object()}}).values;
    games::WvdRunState business(std::move(profile), {"recorded-entry",1,std::make_shared<contracts::SteadyClock>()});
    business.enter_segment(contracts::SegmentBoundary::Initial,1,0);
    const auto expect=[&](const recognition::Request &request,bool hit,const char *stage) {
        auto result=service.evaluate(frame,frame.identity,request,&business);
        if (result.outcome!=(hit ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit))
            throw std::runtime_error(std::string(stage)+":"+result.error_code);
        return result;
    };
    const auto verify_selection = [&](const workflow::Input &action, const char *name) {
        platform::timing::Totals totals;
        platform::timing::Bind bind(&totals);
        const auto start=std::chrono::steady_clock::now();
        expect(action.scene,true,name);
        auto target=expect(action.target,true,"MENU_TARGET");
        const auto elapsed=std::chrono::steady_clock::now()-start;
        std::cout << name << " scene and target " <<
            std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << "ms\n";
        need(totals.sample().counts[static_cast<unsigned>(platform::timing::Counter::OcrCalls)]==0,
            "CONFIRMED_MENU_REPEATED_OCR");
        return target;
    };
    load_frame("city.png");
    expect(menu,false,"MENU_STILL_OPEN");
    load_frame("outskirts.png");
    const auto &area=std::get<workflow::Input>(steps.at("Step0Found").data);
    auto region=verify_selection(area,"OUTSKIRTS");
    need(region.center && region.center->x==655 && region.center->y==881,"OUTSKIRTS_CLICK_POSITION");
    expect(ready,true,"BOOT_OUTSKIRTS");
    expect(menu,true,"OUTSKIRTS_MENU_CHANGED");
    expect(std::get<workflow::AwaitResult>(steps.at("Step0Found@await").data).condition,false,"MENU_NOT_FLOOR_LIST");
    load_frame("list.png");
    auto target=verify_selection(floor_input,"R7_LIST");
    expect(ready,true,"BOOT_FLOOR_LIST");
    expect(menu,true,"MENU_CHANGED");
    need(target.center && target.center->x==655 && target.center->y==702,"R7_CLICK_POSITION");
    expect(post,false,"LIST_NOT_ARRIVAL");
    load_frame("smith.jpg");
    expect(floor_input.scene,false,"SHOP_NOT_LIST");
    expect(post,false,"SHOP_NOT_ARRIVAL");
    load_frame("dungeon.png");
    expect(post,true,"DUNGEON_ARRIVAL");
    for (const std::string name : {"animation.png","disarm.png","reward.png"}) {
        load_frame(name);
        for (const auto *phase : {"reward","disarm"}) {
            const auto observed=service.evaluate(frame,frame.identity,{phase,"1",{0,0,900,1600},
                recognition::CustomParameters{"WvdVision",games::vision::chest_phase(phase)}});
            const bool expected=name==std::string(phase)+".png";
            if (observed.outcome!=(expected ? contracts::RecognitionOutcome::Hit : contracts::RecognitionOutcome::NoHit))
                throw std::runtime_error("CHEST_STAGE_MISMATCH:"+name+":"+phase+":"+observed.error_code);
        }
    }
    std::cout<<"PASS recorded stopped transition, city/dungeon vs shop, title provenance, Boot and R7 menu/target/arrival, animation/disarm/reward\n";
    return 0;
}
inline int run(const fs::path &root) {
    using namespace wvd;
    need(!fs::exists(root), "EXECUTION_SLOT_TEST_REQUIRES_FRESH_ROOT");
    fs::create_directories(root / "data");
    fs::create_directories(root / "source");
    write(root / "source/definition.json", {{"immutable", true}});
    recognition::Bundle source{root / "source", "source-1", {{"definition.json", platform::file_sha256(root / "source/definition.json")}}};
    games::tasks::PipelineCompiler compiler("execution.cache.test");
    compiler.route("Entry", {"Terminal"});
    auto workflow = compiler.finish();
    const auto data = root / "data";
    const games::tasks::ExecutionPublication slot(data, games::tasks::run_admission());
    fs::create_directories(data / "published/old-history");
    write(data / "published/old-history/keep.json", {{"old", "untouched"}});
    const auto old_hash = platform::file_sha256(data / "published/old-history/keep.json");
    auto publish = [&](const auto &graph) {
        return games::tasks::publish_native(graph, source, slot.destination(), J::object(), J::object(), nullptr, {}, {}, {},
            [&](const auto &revision) { slot.prepare(revision); });
    };
    std::string revision;
    std::pair<std::size_t, std::uint64_t> package_size;
    std::array<DWORD, 3> original_flow_id{};
    std::vector<std::pair<fs::path, std::string>> historical_results;
    fs::path last_run;
    // Two independent batches, same frozen version. Real publisher, lease,
    // RunStore terminal write and restart-style disk reopen on every iteration.
    for (unsigned batch = 0; batch < 2; ++batch) for (unsigned round = 0; round < 4; ++round) {
        auto publication = publish(workflow);
        const auto request = "batch-" + std::to_string(batch) + "-" + std::to_string(round);
        const auto ordinal = batch * 4 + round + 1;
        if (ordinal == 1) {
            revision = publication.program.revision;
            need(publication.ownership != nullptr, "FIRST_SLOT_HAS_NO_OWNER");
        } else need(!publication.ownership && publication.program.revision == revision &&
            publication.preparation.at("publication_reused") == true &&
            publication.preparation.at("publication_materialized_bytes") == 0 &&
            size(slot.destination().parent_path()) == package_size &&
            file_id(slot.destination() / "program/flow.json") == original_flow_id, "ROUND_CREATED_ANOTHER_PACKAGE");
        storage::RunStore store(data / "runs", "isolated", ordinal,
            {{"engine_kind", "wvd_native"}, {"request_id", request}, {"program_revision", revision}});
        last_run = store.directory();
        auto rollback = slot.bind(last_run, request, revision);
        if (publication.ownership) publication.ownership->accept();
        if (ordinal == 1) {
            // Acceptance removes the temporary preparation intent. Measure
            // steady storage at the same lifecycle boundary as later rounds.
            package_size = size(slot.destination().parent_path());
            original_flow_id = file_id(slot.destination() / "program/flow.json");
        }
        contracts::RunSnapshot snapshot;
        snapshot.run_id = ordinal;
        snapshot.state = contracts::RunState::Completed;
        snapshot.quiescent = true; snapshot.details_complete = true;
        snapshot.business = business();
        store.save_terminal(snapshot, contracts::SessionResult{});
        historical_results.push_back({last_run / "result.json", platform::file_sha256(last_run / "result.json")});
    }
    auto changed = workflow;
    changed.authoring["cache_test_version"] = 2;
    {
        auto held = platform::BundleLease::open_publication(slot.destination());
        rejects([&] { auto ignored = publish(changed); }, "OWNED_DIRECTORY_DELETE_OPEN_FAILED");
        need(held->revision() == revision && fs::exists(slot.destination() / "program/flow.json"), "LEASE_DID_NOT_PROTECT_PACKAGE");
    }
    // Resume a persisted retirement after releasing the last real reader.
    { auto publication = publish(changed); revision = publication.program.revision; publication.ownership->accept(); }
    for (unsigned version = 3; version <= 6; ++version) {
        changed.authoring["cache_test_version"] = version;
        auto publication = publish(changed);
        revision = publication.program.revision;
        publication.ownership->accept();
        need(size(slot.destination().parent_path()).first == package_size.first, "VERSION_COUNT_GROWS_STORAGE");
    }
    // A binding written before input is reversible if worker creation fails.
    {
        storage::RunStore store(data / "runs", "isolated", 20,
            {{"request_id", "never-started"}, {"program_revision", revision}});
        auto undo = slot.bind(store.directory(), "never-started", revision);
        rejects([&] { slot.prepare(revision); }, "EXECUTION_PUBLICATION_RECORD_UNREADABLE");
        undo();
        slot.prepare(revision);
    }
    {
        storage::RunStore store(data / "runs", "isolated", 21,
            {{"request_id", "protected"}, {"program_revision", revision}});
        auto undo = slot.bind(store.directory(), "protected", revision);
        J terminal{{"run_id", 21}, {"state", "Completed"}, {"quiescent", true}, {"result_saved", true},
            {"details_complete", true}, {"storage_error", ""}, {"business", business()}};
        for (const auto &field : {"quiescent", "result_saved", "details_complete"}) {
            auto bad = terminal; bad[field] = false; write(store.directory() / "result.json", bad);
            rejects([&] { slot.prepare(revision); }, "EXECUTION_PUBLICATION_UNSETTLED");
        }
        auto unknown = terminal; unknown["unresolved_inputs"] = J::array({{{"delivery", "Unknown"}}});
        write(store.directory() / "result.json", unknown);
        rejects([&] { slot.prepare(revision); }, "RUN_PREVIOUS_DELIVERY_UNKNOWN");
        auto title = terminal;
        title["state"] = "UserStopped";
        title["reason"] = "STOP_REQUESTED";
        title["execution"]["active_event"] = {{"event_id","wvd-bound-device-restarted"},
            {"handler_entry","ReconnectBoot_Title@await"}};
        for (const auto *key : {"pending_combat","pending_chest","healing_delivery_unknown",
                                "chest_search_unknown","revival_pending","death_prompt_pending"})
            title["business"][key] = false;
        title["unresolved_inputs"] = J::array({J{{"delivery_state","Sent"},{"delivery_unknown",false},
            {"source_path",R"([{"native_node":"ReconnectBoot_Title"}])"}}});
        write(store.directory() / "result.json", title);
        rejects([&] { slot.prepare(revision); }, "RUN_PREVIOUS_");
        for (int fault = 0; fault < 5; ++fault) {
            auto bad = title;
            if (fault == 0) bad["unresolved_inputs"][0]["delivery_unknown"] = true;
            if (fault == 1) bad["unresolved_inputs"][0]["source_path"] = "payment";
            if (fault == 2) bad["business"]["inn_payment_pending"] = true;
            if (fault == 3) bad["business"]["pending_chest"] = true;
            if (fault == 4) bad["state"] = "Completed";
            write(store.directory() / "result.json", bad);
            rejects([&] { slot.prepare(revision); }, "RUN_PREVIOUS_");
        }
        auto pending = terminal; pending["business"]["inn_payment_pending"] = true;
        write(store.directory() / "result.json", pending);
        rejects([&] { slot.prepare(revision); }, "RUN_PREVIOUS_EFFECT_UNSETTLED");
        auto mismatch = terminal; mismatch["run_id"] = 22;
        write(store.directory() / "result.json", mismatch);
        rejects([&] { slot.prepare(revision); }, "EXECUTION_PUBLICATION_RUN_MISMATCH");
        write(store.directory() / "result.json", terminal);
        slot.prepare(revision);
    }
    // Malformed marker and extra files fail closed; no cache miss fallback.
    const auto layout_path = slot.destination() / "publication-layout.json";
    { std::ifstream input(layout_path); auto layout = J::parse(input); input.close();
      write(layout_path, {{"schema", 99}});
      rejects([&] { auto ignored = publish(changed); }, "PUBLICATION_LAYOUT_INVALID");
      write(layout_path, layout); }
    write(slot.destination().parent_path() / "foreign.json", {{"keep", true}});
    rejects([&] { slot.prepare(revision); }, "EXECUTION_PUBLICATION_UNKNOWN_ENTRY");
    need(fs::remove(slot.destination().parent_path() / "foreign.json"), "OWNED_TEST_FILE_CLEANUP_FAILED");
    const auto state_path = data / "execution-publication/state.json";
    { std::ifstream input(state_path); auto saved = J::parse(input); input.close();
      auto bad = saved; bad["directory_identity"][2] = saved.at("directory_identity").at(2).get<std::uint32_t>() ^ 1u;
      write(state_path, bad);
      rejects([&] { slot.prepare(revision); }, "EXECUTION_PUBLICATION_IDENTITY_CHANGED");
      write(state_path, saved); }
    need(platform::file_sha256(data / "published/old-history/keep.json") == old_hash, "OLD_HISTORY_TOUCHED");
    for (const auto &[path, hash] : historical_results)
        need(platform::file_sha256(path) == hash, "BUSINESS_HISTORY_CHANGED");
    write(root / "result.json", {{"passed", true}, {"same_version_batches", 2}, {"same_version_rounds", 8},
        {"versions", 6}, {"current_revision", revision}, {"package_files", package_size.first}, {"first_package_bytes", package_size.second},
        {"historical_results_unchanged", historical_results.size()}, {"device_inputs", 0},
        {"checks", {"reuse_zero_materialization", "version_retirement", "live_lease_veto", "retirement_resume",
            "start_binding_rollback", "missing_terminal", "unknown_and_pending", "terminal_flags", "identity_mismatch",
            "corrupt_layout", "unknown_entry", "old_history_untouched"}}});
    return 0;
}
inline int reopen(const fs::path &root) {
    std::ifstream input(root / "result.json");
    const auto proof = J::parse(input);
    need(proof.at("passed") == true && proof.at("device_inputs") == 0, "EXECUTION_SLOT_PROOF_REQUIRED");
    const auto state = root / "data/execution-publication/state.json";
    const auto before = wvd::platform::file_sha256(state);
    wvd::games::tasks::ExecutionPublication(root / "data", wvd::games::tasks::run_admission()).prepare(proof.at("current_revision").get<std::string>());
    need(wvd::platform::file_sha256(state) == before, "REOPEN_REWROTE_STATE_OR_REPLAYED_RUN");
    return 0;
}
}
