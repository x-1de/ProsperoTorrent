// Test helper: makes a .torrent from a folder or file and seeds it with libtorrent.
//   test_seeder PATH OUT.torrent PORT [--corrupt] [--limit BYTES_PER_SEC]
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/address.hpp>
#include <libtorrent/ip_filter.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_params.hpp>
#include <libtorrent/torrent_flags.hpp>
#include <libtorrent/torrent_status.hpp>

namespace lt = libtorrent;

int main(int argc, char** argv) {
  std::string path = argv[1], out = argv[2], port = argv[3];
  bool corrupt = false;
  int limit = 0;
  for (int i = 4; i < argc; i++) {
    if (!std::strcmp(argv[i], "--corrupt")) corrupt = true;
    if (!std::strcmp(argv[i], "--limit")) limit = std::atoi(argv[++i]);
  }
  std::string parent = path.substr(0, path.rfind('/'));
  if (!std::ifstream(out)) {
    lt::create_torrent t(lt::list_files(path), 64 * 1024, lt::create_torrent::v1_only);
    lt::set_piece_hashes(t, parent);
    auto buf = t.generate_buf();
    std::ofstream(out, std::ios::binary).write(buf.data(), std::streamsize(buf.size()));
  }
  std::ifstream f(out, std::ios::binary);
  std::string data((std::istreambuf_iterator<char>(f)), {});
  lt::settings_pack p;
  p.set_str(lt::settings_pack::listen_interfaces, "0.0.0.0:" + port);
  p.set_bool(lt::settings_pack::enable_dht, false);
  p.set_bool(lt::settings_pack::enable_lsd, false);
  p.set_bool(lt::settings_pack::enable_upnp, false);
  p.set_bool(lt::settings_pack::enable_natpmp, false);
  p.set_bool(lt::settings_pack::allow_multiple_connections_per_pid, true);
  p.set_int(lt::settings_pack::upload_rate_limit, limit);
  p.set_int(lt::settings_pack::unchoke_slots_limit, -1);
  p.set_int(lt::settings_pack::connections_limit, 1000);
  p.set_int(lt::settings_pack::mixed_mode_algorithm, lt::settings_pack::prefer_tcp);
  lt::session ses{lt::session_params(p)};
  lt::ip_filter all;  // libtorrent exempts local addresses from the limits by default
  all.add_rule(lt::make_address_v4("0.0.0.0"), lt::make_address_v4("255.255.255.255"), 1u << static_cast<std::uint32_t>(lt::session::global_peer_class_id));
  ses.set_peer_class_filter(all);
  auto atp = lt::load_torrent_buffer(data);
  atp.save_path = parent;
  atp.flags &= ~lt::torrent_flags::auto_managed;
  atp.flags &= ~lt::torrent_flags::paused;
  atp.flags |= lt::torrent_flags::seed_mode;
  if (corrupt) ses.apply_settings([] { lt::settings_pack q; q.set_bool(lt::settings_pack::disable_hash_checks, true); return q; }());
  auto h = ses.add_torrent(atp);
  std::cout << lt::make_magnet_uri(atp) << "&x.pe=127.0.0.1:" << port << std::endl;
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
