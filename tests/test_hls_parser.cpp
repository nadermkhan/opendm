#include "core/hls_parser.hpp"
#include <cassert>
#include <iostream>

int main() {
    std::cout << "=== Running OpenDM HLS Parser Tests ===" << std::endl;

    // 1. Master playlist parsing & variant sorting
    {
        const std::string master_m3u8 =
            "#EXTM3U\n"
            "#EXT-X-VERSION:4\n"
            "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"audio/en.m3u8\"\n"
            "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"Vietnamese\",LANGUAGE=\"vi\",URI=\"subs/vi.m3u8\"\n"
            "#EXT-X-STREAM-INF:BANDWIDTH=1200000,RESOLUTION=854x480,CODECS=\"avc1.4d401f,mp4a.40.2\",AUDIO=\"audio\",SUBTITLES=\"subs\"\n"
            "480p/index.m3u8\n"
            "#EXT-X-STREAM-INF:BANDWIDTH=4800000,RESOLUTION=1920x1080,FRAME-RATE=60.000,CODECS=\"avc1.64002a,mp4a.40.2\",AUDIO=\"audio\"\n"
            "1080p/index.m3u8\n";

        opendm::HlsPlaylist pl;
        std::string err;
        assert(opendm::HlsParser::parse_m3u8(master_m3u8, "https://cdn.example.com/vod/master.m3u8", pl, &err));
        assert(pl.is_master == true);
        assert(pl.variants.size() == 2);
        assert(pl.renditions.size() == 2);

        const auto* best = opendm::HlsParser::select_best_variant(pl);
        assert(best != nullptr);
        assert(best->height == 1080);
        assert(best->url == "https://cdn.example.com/vod/1080p/index.m3u8");
        assert(opendm::HlsParser::format_variant_label(*best).find("1080p") != std::string::npos);
        assert(opendm::HlsParser::format_variant_label(*best).find("60fps") != std::string::npos);
        assert(pl.renditions[0].url == "https://cdn.example.com/vod/audio/en.m3u8");
        assert(pl.renditions[1].url == "https://cdn.example.com/vod/subs/vi.m3u8");
        std::cout << "  [PASS] Master HLS playlist parsing & sorting verified." << std::endl;
    }

    // 2. Media playlist with #EXT-X-MAP, AES-128 key, and VOD ENDLIST
    {
        const std::string media_m3u8 =
            "\xEF\xBB\xBF#EXTM3U\n"
            "#EXT-X-TARGETDURATION:6\n"
            "#EXT-X-MAP:URI=\"init.mp4\"\n"
            "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\",IV=0x00000000000000000000000000000001\n"
            "#EXTINF:6.000,\n"
            "seg0.m4s\n"
            "#EXTINF:4.500,\n"
            "seg1.m4s\n"
            "#EXT-X-ENDLIST\n";

        opendm::HlsPlaylist pl;
        std::string err;
        assert(opendm::HlsParser::parse_m3u8(media_m3u8, "https://cdn.example.com/hls/v1/stream.m3u8", pl, &err));
        assert(pl.is_master == false);
        assert(pl.has_endlist == true);
        assert(pl.is_live == false);
        assert(pl.init_map_url == "https://cdn.example.com/hls/v1/init.mp4");
        assert(pl.key.is_encrypted() && !pl.key.is_drm());
        assert(pl.key.uri == "https://cdn.example.com/hls/v1/key.bin");
        assert(pl.segments.size() == 2);
        assert(pl.segments[0].url == "https://cdn.example.com/hls/v1/seg0.m4s");
        assert(pl.total_duration_sec > 10.4 && pl.total_duration_sec < 10.6);
        std::cout << "  [PASS] Media HLS playlist with MAP, AES-128 & ENDLIST verified." << std::endl;
    }

    // 3. Reject invalid manifest & detect DRM / live stream
    {
        opendm::HlsPlaylist pl;
        std::string err;
        assert(!opendm::HlsParser::parse_m3u8("<html>not a playlist</html>", "https://example.com/", pl, &err));

        const std::string live_drm =
            "#EXTM3U\n"
            "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://license\"\n"
            "#EXTINF:2.0,\n"
            "chunk0.ts\n";
        assert(opendm::HlsParser::parse_m3u8(live_drm, "https://example.com/live.m3u8", pl, &err));
        assert(pl.is_live == true);
        assert(pl.key.is_drm() == true);
        std::cout << "  [PASS] Invalid rejection, live detection & DRM detection verified." << std::endl;
    }

    std::cout << "All HLS Parser tests passed!" << std::endl;
    return 0;
}
