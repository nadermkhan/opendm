#include "core/youtube_engine.hpp"
#include "core/download_session.hpp"
#include "core/download_queue.hpp"
#include "core/win32_unicode.hpp"
#include "ipc/ipc_server.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_set>

namespace fs = std::filesystem;
using namespace opendm;

static void test_url_classification_and_ids() {
    std::cout << "[Test 1] YouTube playlist URL classification & ID extraction..." << std::endl;

    assert(YouTubeEngine::extract_playlist_id("https://www.youtube.com/playlist?list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI") ==
           "PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI");
    assert(YouTubeEngine::extract_playlist_id("https://music.youtube.com/watch?v=dQw4w9WgXcQ&list=OLAK5uy_n9f7a8b9c") ==
           "OLAK5uy_n9f7a8b9c");
    assert(YouTubeEngine::extract_playlist_id("https://m.youtube.com/playlist?list=UU_x5XG1OV2P6uZZ5FSM9Ttw") ==
           "UU_x5XG1OV2P6uZZ5FSM9Ttw");
    assert(YouTubeEngine::extract_playlist_id("https://music.youtube.com/browse/VLPLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI") ==
           "PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI");
    assert(YouTubeEngine::extract_playlist_id("www.youtube.com/playlist?list=PL1234567890") ==
           "PL1234567890");
    assert(YouTubeEngine::extract_playlist_id("https://example.com/playlist?list=PL1234567890") == "");
    assert(YouTubeEngine::extract_playlist_id("example.com/playlist?list=PL1234567890") == "");

    assert(YouTubeEngine::classify_url("https://www.youtube.com/playlist?list=PL1234567890") ==
           YouTubeUrlKind::PURE_PLAYLIST);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=PL1234567890") ==
           YouTubeUrlKind::VIDEO_IN_PLAYLIST);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ") ==
           YouTubeUrlKind::SINGLE_VIDEO);

    // Mixes (RD... other than curated RDCLAK5uy_)
    assert(YouTubeEngine::is_mix_playlist_id("RDdQw4w9WgXcQ") == true);
    assert(YouTubeEngine::is_mix_playlist_id("RDMM") == true);
    assert(YouTubeEngine::is_mix_playlist_id("RDCLAK5uy_kL34abc") == false);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=RDdQw4w9WgXcQ") ==
           YouTubeUrlKind::SINGLE_VIDEO);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/playlist?list=RDdQw4w9WgXcQ") ==
           YouTubeUrlKind::UNSUPPORTED_MIX);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/playlist?list=RDCLAK5uy_kL34abc") ==
           YouTubeUrlKind::PURE_PLAYLIST);

    // Private account lists
    assert(YouTubeEngine::is_private_account_playlist_id("WL") == true);
    assert(YouTubeEngine::is_private_account_playlist_id("LL") == true);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/playlist?list=WL") ==
           YouTubeUrlKind::UNSUPPORTED_PRIVATE);
    assert(YouTubeEngine::classify_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=WL") ==
           YouTubeUrlKind::SINGLE_VIDEO);

    assert(YouTubeEngine::is_youtube_url("https://www.youtube.com/playlist?list=PL1234567890") == false);
    assert(YouTubeEngine::is_playlist_url("https://www.youtube.com/playlist?list=PL1234567890") == true);
    assert(YouTubeEngine::is_pure_playlist_url("https://www.youtube.com/playlist?list=PL1234567890") == true);
    assert(YouTubeEngine::is_pure_playlist_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=PL1234567890") == false);
    std::cout << "[PASS] URL classification passed." << std::endl;
}

static void test_yt_initial_data_and_browse_parser() {
    std::cout << "[Test 2] HTML ytInitialData extraction & InnerTube browse/continuation parsing..." << std::endl;

    std::string html = R"html(
        <html><head><script>
        var ytInitialData = {"metadata":{"playlistMetadataRenderer":{"title":"My Test Playlist \"Special\" {Braces}"}},
        "header":{"playlistHeaderRenderer":{"title":{"simpleText":"My Test Playlist"},"ownerText":{"runs":[{"text":"TestChannel"}]},"numVideosText":{"runs":[{"text":"3 videos"}]}}},
        "contents":{"twoColumnBrowseResultsRenderer":{"tabs":[{"tabRenderer":{"content":{"sectionListRenderer":{"contents":[{"itemSectionRenderer":{"contents":[{"playlistVideoListRenderer":{"contents":[
            {"playlistVideoRenderer":{"videoId":"vid11111111","title":{"runs":[{"text":"First Video"}]},"shortBylineText":{"runs":[{"text":"AuthorOne"}]},"lengthSeconds":"125","index":{"simpleText":"1"},"navigationEndpoint":{"watchEndpoint":{"videoId":"vid11111111"}}}},
            {"playlistVideoRenderer":{"videoId":"vid22222222","title":{"simpleText":"[Private video]"},"isPlayable":false,"index":{"simpleText":"2"}}},
            {"continuationItemRenderer":{"continuationEndpoint":{"continuationCommand":{"token":"CONT_TOKEN_PAGE2"}}}}
        ]}}]}}]}}}}]}}};
        </script></head></html>
    )html";

    std::string extracted;
    assert(YouTubeEngine::extract_yt_initial_data_json(html, extracted));
    assert(extracted.find("CONT_TOKEN_PAGE2") != std::string::npos);

    YouTubePlaylistInfo pl_info;
    std::string next_tok;
    std::unordered_set<std::string> seen;
    std::string err;
    assert(YouTubeEngine::parse_playlist_browse_response(
        extracted, "PLtest123", pl_info, next_tok, seen, false, &err));

    assert(pl_info.title == "My Test Playlist");
    assert(pl_info.author == "TestChannel");
    assert(pl_info.declared_count == 3);
    assert(next_tok == "CONT_TOKEN_PAGE2");
    assert(pl_info.items.size() == 2);
    assert(pl_info.items[0].video_id == "vid11111111");
    assert(pl_info.items[0].title == "First Video");
    assert(pl_info.items[0].duration_seconds == 125);
    assert(pl_info.items[0].is_playable == true);
    assert(pl_info.items[1].video_id == "vid22222222");
    assert(pl_info.items[1].is_playable == false);

    // Continuation page with duplicate vid11111111 skipped and vid33333333 added
    std::string cont_json = R"json({
        "onResponseReceivedActions": [{
            "appendContinuationItemsAction": {
                "continuationItems": [
                    {"playlistVideoRenderer":{"videoId":"vid11111111","title":{"simpleText":"Duplicate Video"},"lengthSeconds":"90","navigationEndpoint":{"watchEndpoint":{"videoId":"vid11111111"}}}},
                    {"playlistVideoRenderer":{"videoId":"vid33333333","title":{"simpleText":"Third Video"},"shortBylineText":{"runs":[{"text":"AuthorThree"}]},"lengthText":{"simpleText":"1:02:03"},"navigationEndpoint":{"watchEndpoint":{"videoId":"vid33333333"}}}}
                ]
            }
        }]
    })json";

    std::string next_tok2;
    assert(YouTubeEngine::parse_playlist_browse_response(
        cont_json, "PLtest123", pl_info, next_tok2, seen, true, &err));
    assert(next_tok2.empty());
    assert(pl_info.items.size() == 3);
    assert(pl_info.items[2].video_id == "vid33333333");
    assert(pl_info.items[2].duration_seconds == 3723);
    assert(pl_info.items[2].is_playable == true);

    // Private/alert error check
    std::string alert_json = R"json({
        "alerts": [{"alertRenderer": {"type": "ERROR", "text": {"runs": [{"text": "This playlist does not exist."}]}}}]
    })json";
    YouTubePlaylistInfo bad_info;
    std::unordered_set<std::string> bad_seen;
    std::string bad_tok;
    std::string bad_err;
    assert(!YouTubeEngine::parse_playlist_browse_response(
        alert_json, "PLbad", bad_info, bad_tok, bad_seen, false, &bad_err));
    assert(bad_err.find("does not exist") != std::string::npos);

    // 2026 ViewModel schema: pageHeaderRenderer + lockupViewModel + continuationItemViewModel
    // Also ensures outer sectionListRenderer continuationItemViewModel is ignored when Sec 0 has its own items
    std::string vm_json = R"json({
        "header": {
            "pageHeaderRenderer": {
                "pageTitle": "Fallback Title",
                "content": {
                    "pageHeaderViewModel": {
                        "title": {"dynamicTextViewModel": {"text": {"content": "Popular Music Videos"}}},
                        "metadata": {
                            "contentMetadataViewModel": {
                                "metadataRows": [
                                    {"metadataParts": [{"avatarStack": {"avatarStackViewModel": {"text": {"content": "by Music"}}}}]},
                                    {"metadataParts": [
                                        {"text": {"content": "Playlist"}},
                                        {"text": {"content": "1,045,680,022 views"}},
                                        {"text": {"content": "182 videos"}}
                                    ]}
                                ]
                            }
                        }
                    }
                }
            }
        },
        "alerts": [
            {"alertWithButtonRenderer": {"type": "INFO", "text": {"simpleText": "Unavailable videos are hidden"}}}
        ],
        "contents": {
            "twoColumnBrowseResultsRenderer": {
                "tabs": [{
                    "tabRenderer": {
                        "content": {
                            "sectionListRenderer": {
                                "contents": [
                                    {
                                        "itemSectionRenderer": {
                                            "contents": [
                                                {
                                                    "lockupViewModel": {
                                                        "contentId": "fOT0BUpITw8",
                                                        "contentType": "LOCKUP_CONTENT_TYPE_VIDEO",
                                                        "metadata": {
                                                            "lockupMetadataViewModel": {
                                                                "title": {"content": "First VM Track"},
                                                                "metadata": {
                                                                    "contentMetadataViewModel": {
                                                                        "metadataRows": [
                                                                            {"metadataParts": [{"text": {"content": "Peso Pluma", "commandRuns": [{"onTap": {"innertubeCommand": {"browseEndpoint": {"browseId": "UC123"}}}}]}}]},
                                                                            {"metadataParts": [{"text": {"content": "783M views"}}, {"text": {"content": "2y ago"}}]}
                                                                        ]
                                                                    }
                                                                }
                                                            }
                                                        },
                                                        "contentImage": {
                                                            "thumbnailViewModel": {
                                                                "overlays": [{
                                                                    "thumbnailBottomOverlayViewModel": {
                                                                        "badges": [{"thumbnailBadgeViewModel": {"text": "3:55", "badgeStyle": "THUMBNAIL_OVERLAY_BADGE_STYLE_DEFAULT"}}]
                                                                    }
                                                                }]
                                                            }
                                                        },
                                                        "rendererContext": {
                                                            "commandContext": {
                                                                "onTap": {
                                                                    "innertubeCommand": {
                                                                        "watchEndpoint": {"videoId": "fOT0BUpITw8", "index": 0}
                                                                    }
                                                                }
                                                            }
                                                        }
                                                    }
                                                },
                                                {
                                                    "lockupViewModel": {
                                                        "contentId": "upcom111111",
                                                        "contentType": "LOCKUP_CONTENT_TYPE_VIDEO",
                                                        "metadata": {"lockupMetadataViewModel": {"title": {"content": "Upcoming Premiere"}}},
                                                        "contentImage": {
                                                            "thumbnailViewModel": {
                                                                "overlays": [{
                                                                    "thumbnailBottomOverlayViewModel": {
                                                                        "badges": [{"thumbnailBadgeViewModel": {"text": "UPCOMING", "badgeStyle": "THUMBNAIL_OVERLAY_BADGE_STYLE_UPCOMING"}}]
                                                                    }
                                                                }]
                                                            }
                                                        },
                                                        "rendererContext": {"commandContext": {"onTap": {"innertubeCommand": {"watchEndpoint": {"videoId": "upcom111111", "index": 1}}}}}
                                                    }
                                                },
                                                {
                                                    "lockupViewModel": {
                                                        "contentId": "PLnestedShelf",
                                                        "contentType": "LOCKUP_CONTENT_TYPE_PLAYLIST",
                                                        "metadata": {"lockupMetadataViewModel": {"title": {"content": "Nested Playlist Ignored"}}}
                                                    }
                                                },
                                                {
                                                    "continuationItemViewModel": {
                                                        "continuationCommand": {
                                                            "innertubeCommand": {
                                                                "continuationCommand": {"token": "VM_CONT_PAGE_2"}
                                                            }
                                                        }
                                                    }
                                                }
                                            ]
                                        }
                                    },
                                    {
                                        "continuationItemViewModel": {
                                            "continuationCommand": {
                                                "innertubeCommand": {
                                                    "continuationCommand": {"token": "OUTER_RECOMMENDED_SHELF_TOKEN"}
                                                }
                                            }
                                        }
                                    }
                                ]
                            }
                        }
                    }
                }]
            }
        }
    })json";

    YouTubePlaylistInfo vm_info;
    std::string vm_tok;
    std::unordered_set<std::string> vm_seen;
    std::string vm_err;
    assert(YouTubeEngine::parse_playlist_browse_response(
        vm_json, "PLvmTest", vm_info, vm_tok, vm_seen, false, &vm_err));
    assert(vm_info.title == "Popular Music Videos");
    assert(vm_info.author == "Music");
    assert(vm_info.declared_count == 182);
    assert(vm_tok == "VM_CONT_PAGE_2");
    assert(vm_info.items.size() == 2);
    assert(vm_info.items[0].video_id == "fOT0BUpITw8");
    assert(vm_info.items[0].title == "First VM Track");
    assert(vm_info.items[0].author == "Peso Pluma");
    assert(vm_info.items[0].duration_seconds == 235);
    assert(vm_info.items[0].index == 1);
    assert(vm_info.items[0].is_playable == true);
    assert(vm_info.items[1].video_id == "upcom111111");
    assert(vm_info.items[1].index == 2);
    assert(vm_info.items[1].is_playable == false);

    // Continuation page with lockupViewModel
    std::string vm_cont_json = R"json({
        "onResponseReceivedActions": [{
            "appendContinuationItemsAction": {
                "continuationItems": [{
                    "lockupViewModel": {
                        "contentId": "1STyaZA7-BY",
                        "contentType": "LOCKUP_CONTENT_TYPE_VIDEO",
                        "metadata": {"lockupMetadataViewModel": {"title": {"content": "Page 2 Track"}}},
                        "contentImage": {"thumbnailViewModel": {"overlays": [{"thumbnailBottomOverlayViewModel": {"badges": [{"thumbnailBadgeViewModel": {"text": "4:16"}}]}}]}},
                        "rendererContext": {"commandContext": {"onTap": {"innertubeCommand": {"watchEndpoint": {"videoId": "1STyaZA7-BY", "index": 100}}}}}
                    }
                }]
            }
        }]
    })json";
    std::string vm_tok2;
    assert(YouTubeEngine::parse_playlist_browse_response(
        vm_cont_json, "PLvmTest", vm_info, vm_tok2, vm_seen, true, &vm_err));
    assert(vm_tok2.empty());
    assert(vm_info.items.size() == 3);
    assert(vm_info.items[2].video_id == "1STyaZA7-BY");
    assert(vm_info.items[2].index == 101);
    assert(vm_info.items[2].duration_seconds == 256);

    // Shorts playlist: richGridRenderer -> richItemRenderer -> shortsLockupViewModel
    std::string shorts_json = R"json({
        "header": {
            "pageHeaderRenderer": {
                "pageTitle": "YouTube Shorts",
                "content": {"pageHeaderViewModel": {"title": {"dynamicTextViewModel": {"text": {"content": "YouTube Shorts"}}}}}
            }
        },
        "contents": {
            "twoColumnBrowseResultsRenderer": {
                "tabs": [{
                    "tabRenderer": {
                        "content": {
                            "sectionListRenderer": {
                                "contents": [{
                                    "itemSectionRenderer": {
                                        "contents": [{
                                            "richGridRenderer": {
                                                "contents": [{
                                                    "richItemRenderer": {
                                                        "content": {
                                                            "shortsLockupViewModel": {
                                                                "overlayMetadata": {"primaryText": {"content": "Cool Short Clip"}},
                                                                "onTap": {"innertubeCommand": {"reelWatchEndpoint": {"videoId": "POo7H0fxQMw"}}}
                                                            }
                                                        }
                                                    }
                                                }]
                                            }
                                        }]
                                    }
                                }]
                            }
                        }
                    }
                }]
            }
        }
    })json";
    YouTubePlaylistInfo sh_info;
    std::string sh_tok;
    std::unordered_set<std::string> sh_seen;
    assert(YouTubeEngine::parse_playlist_browse_response(
        shorts_json, "PLshorts1", sh_info, sh_tok, sh_seen, false, &vm_err));
    assert(sh_info.title == "YouTube Shorts");
    assert(sh_info.items.size() == 1);
    assert(sh_info.items[0].video_id == "POo7H0fxQMw");
    assert(sh_info.items[0].title == "Cool Short Clip");
    assert(sh_info.items[0].is_playable == true);

    std::cout << "[PASS] HTML & InnerTube playlist parser passed." << std::endl;
}

static void test_preset_selection_and_ffmpeg_gating() {
    std::cout << "[Test 3] Format preset selection & FFmpeg gating..." << std::endl;

    YouTubeVideoInfo vinfo;
    vinfo.video_id = "dQw4w9WgXcQ";
    vinfo.title = "Sample";

    YouTubeFormat f2160_webm;
    f2160_webm.itag = 313;
    f2160_webm.height = 2160;
    f2160_webm.container = "WEBM";
    f2160_webm.bitrate = 12000000;
    f2160_webm.url = "https://rr1.googlevideo.com/videoplayback?itag=313";

    YouTubeFormat f1080_mp4;
    f1080_mp4.itag = 137;
    f1080_mp4.height = 1080;
    f1080_mp4.container = "MP4";
    f1080_mp4.bitrate = 4000000;
    f1080_mp4.url = "https://rr1.googlevideo.com/videoplayback?itag=137";

    YouTubeFormat f720_mp4;
    f720_mp4.itag = 136;
    f720_mp4.height = 720;
    f720_mp4.container = "MP4";
    f720_mp4.bitrate = 2000000;
    f720_mp4.url = "https://rr1.googlevideo.com/videoplayback?itag=136";

    YouTubeFormat f360_prog;
    f360_prog.itag = 18;
    f360_prog.height = 360;
    f360_prog.container = "MP4";
    f360_prog.bitrate = 500000;
    f360_prog.is_progressive = true;
    f360_prog.url = "https://rr1.googlevideo.com/videoplayback?itag=18";

    YouTubeFormat a_m4a;
    a_m4a.itag = 140;
    a_m4a.container = "M4A";
    a_m4a.bitrate = 128000;
    a_m4a.is_audio = true;
    a_m4a.url = "https://rr1.googlevideo.com/videoplayback?itag=140";

    YouTubeFormat a_opus;
    a_opus.itag = 251;
    a_opus.container = "WEBM";
    a_opus.bitrate = 160000;
    a_opus.is_audio = true;
    a_opus.url = "https://rr1.googlevideo.com/videoplayback?itag=251";

    vinfo.video_formats = {f2160_webm, f1080_mp4, f720_mp4};
    vinfo.progressive_formats = {f360_prog};
    vinfo.audio_formats = {a_m4a, a_opus};

    YouTubeFormat sel_v, sel_a;
    bool muxed = false;

    // Without ffmpeg: must avoid 2160p WEBM adaptive and choose 1080p MP4 + M4A
    assert(YouTubeEngine::select_format_for_preset(vinfo, YouTubeQualityPreset::BEST_AVAILABLE, false, sel_v, sel_a, muxed));
    assert(sel_v.itag == 137);
    assert(sel_a.itag == 140);
    assert(muxed == true);

    // With ffmpeg: 2160p WEBM is eligible
    assert(YouTubeEngine::select_format_for_preset(vinfo, YouTubeQualityPreset::BEST_AVAILABLE, true, sel_v, sel_a, muxed));
    assert(sel_v.itag == 313);
    assert(muxed == true);

    // 720p cap picks 720p MP4
    assert(YouTubeEngine::select_format_for_preset(vinfo, YouTubeQualityPreset::P720, false, sel_v, sel_a, muxed));
    assert(sel_v.itag == 136);

    // Audio-only picks M4A 140
    assert(YouTubeEngine::select_format_for_preset(vinfo, YouTubeQualityPreset::AUDIO_BEST_M4A, false, sel_v, sel_a, muxed));
    assert(sel_v.url.empty());
    assert(sel_a.itag == 140);
    assert(muxed == false);

    assert(quality_preset_from_string("1080p") == YouTubeQualityPreset::P1080);
    assert(quality_preset_to_string(YouTubeQualityPreset::AUDIO_BEST_M4A) == "audio_m4a");
    std::cout << "[PASS] Preset selection passed." << std::endl;
}

static void test_lazy_session_serialize_and_queue_enqueue() {
    std::cout << "[Test 4] Lazy DownloadSession persistence & QueueManager playlist enqueue..." << std::endl;

    fs::path tmp_root = fs::temp_directory_path() / "opendm_yt_playlist_test";
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    fs::create_directories(tmp_root, ec);

    fs::path storage_json = tmp_root / "downloads.json";
    auto& qm = QueueManager::instance();
    qm.clear_all();
    qm.set_storage_path(sys::path_to_utf8(storage_json));

    PlaylistEnqueueRequest req;
    req.playlist_id = "PLtestQueue";
    req.playlist_title = "Album: Best/Hits?";
    req.quality = YouTubeQualityPreset::P1080;
    req.base_dir = sys::path_to_utf8(tmp_root);
    req.create_subfolder = true;
    req.prefix_index = true;
    req.add_only = true;
    req.items = {
        {1, "vidAAAA1111", "Duplicate Title", "Ch", 120, true, ""},
        {2, "vidBBBB2222", "Duplicate Title", "Ch", 130, true, ""},
        {3, "vidCCCC3333", "[Private video]", "", 0, false, "Private video"},
        {4, "vidAAAA1111", "Duplicate ID", "Ch", 120, true, ""}
    };

    auto res = qm.enqueue_youtube_playlist(req);
    assert(res.queued_count == 2);
    assert(res.skipped_unplayable == 1);
    assert(res.skipped_duplicates == 1);
    assert(fs::exists(storage_json, ec));

    auto s1 = qm.find_session(res.session_ids[0]);
    auto s2 = qm.find_session(res.session_ids[1]);
    assert(s1 && s2);
    assert(s1->get_url() == "https://www.youtube.com/watch?v=vidAAAA1111");
    assert(s1->has_youtube_lazy_source());
    assert(s1->get_youtube_video_id() == "vidAAAA1111");
    assert(s1->get_youtube_quality_preset() == "1080p");
    assert(s1->get_filename() == "001 - Duplicate Title.mp4");
    assert(s2->get_filename() == "002 - Duplicate Title.mp4");

    // Roundtrip serialization preserves lazy fields & canonical watch URL
    std::string dump = s1->serialize();
    auto restored = DownloadSession::deserialize(dump);
    assert(restored);
    assert(restored->get_url() == "https://www.youtube.com/watch?v=vidAAAA1111");
    assert(restored->get_youtube_video_id() == "vidAAAA1111");
    assert(restored->get_youtube_quality_preset() == "1080p");

    // Verify collision-safe naming even without prefix_index
    PlaylistEnqueueRequest no_prefix_req = req;
    no_prefix_req.prefix_index = false;
    no_prefix_req.items = {
        {1, "vidDDDD4444", "SameTrack", "Ch", 60, true, ""},
        {2, "vidEEEE5555", "SameTrack", "Ch", 60, true, ""}
    };
    auto res2 = qm.enqueue_youtube_playlist(no_prefix_req);
    assert(res2.queued_count == 2);
    auto s3 = qm.find_session(res2.session_ids[0]);
    auto s4 = qm.find_session(res2.session_ids[1]);
    assert(s3 && s4);
    assert(s3->get_filename() == "SameTrack.mp4");
    assert(s4->get_filename() == "SameTrack (2).mp4");

    // IPC filter bypass & prefer_single_video flag test for playlist URLs
    IpcServer ipc("/tmp/opendm_playlist_ipc_test.sock");
    ipc.set_gui_mode(true);
    DownloadPromptInfo captured;
    bool got_prompt = false;
    ipc.set_download_prompt_callback([&](const DownloadPromptInfo& info) {
        captured = info;
        got_prompt = true;
    });
    assert(ipc.start());

    std::string pl_intercept = R"({"action":"intercept_download","url":"https://www.youtube.com/playlist?list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI","content_type":"text/html","status_code":200})";
    std::string pl_resp = IpcServer::send_command(pl_intercept, "/tmp/opendm_playlist_ipc_test.sock");
    assert(pl_resp.find("\"status\": \"prompting\"") != std::string::npos);
    assert(got_prompt);
    assert(captured.url == "https://www.youtube.com/playlist?list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI");
    assert(captured.prefer_single_video == false);
    assert(captured.filename != "playlist.mp4");

    got_prompt = false;
    std::string sv_req = R"({"action":"download","url":"https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI","is_user_action":"true","prefer_single_video":"true"})";
    std::string sv_resp = IpcServer::send_command(sv_req, "/tmp/opendm_playlist_ipc_test.sock");
    assert(sv_resp.find("\"status\": \"prompting\"") != std::string::npos);
    assert(got_prompt);
    assert(captured.prefer_single_video == true);

    got_prompt = false;
    std::string fp_req = R"({"action":"download","url":"https://www.youtube.com/watch?v=dQw4w9WgXcQ&list=PLFgquLnL59alCl_2TQvOiD5Vgm1hCaGSI","is_user_action":"true","force_playlist":"true"})";
    std::string fp_resp = IpcServer::send_command(fp_req, "/tmp/opendm_playlist_ipc_test.sock");
    assert(fp_resp.find("\"status\": \"prompting\"") != std::string::npos);
    assert(got_prompt);
    assert(captured.force_playlist == true);

    ipc.stop();
    qm.clear_all();
    fs::remove_all(tmp_root, ec);
    std::cout << "[PASS] Lazy persistence, playlist enqueue & IPC playlist bypass passed." << std::endl;
}

int main() {
    test_url_classification_and_ids();
    test_yt_initial_data_and_browse_parser();
    test_preset_selection_and_ffmpeg_gating();
    test_lazy_session_serialize_and_queue_enqueue();
    std::cout << "All YouTube Playlist unit tests passed!" << std::endl;
    return 0;
}
