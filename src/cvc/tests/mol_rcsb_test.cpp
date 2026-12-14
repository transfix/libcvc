// The RCSB component (cvc://components/mol/rcsb.ari, arimol's File > Search the PDB) against a
// localhost stand-in for RCSB's three services: the Search API (a GET with the query as ?json=),
// the data service's GraphQL (a GET with ?query=) and the file server (<ID>.cif). The component's
// JOB.urls.* point it there, so nothing here reaches rcsb.org. Headless: an AppRuntime and a
// backend that clicks one button. It checks a word search page by page, a PDB ID looked up without
// a search, no entries, a service that fails, entries opened into the dataset the document names
// (decoded as molecules from the server's mmCIF files, one with chain ids of two characters as the
// largest entries have), the network off, and two apps searching at once, each with its own
// results.

#include "local_http_server.h"

#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/net_intrinsics.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/mol/molecule.h>
#include <cvc/net/http_client.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <thread>
#include <vector>

#ifndef CVC_REPO_DIR
#error "CVC_REPO_DIR must name the source tree"
#endif

namespace {

namespace fs = std::filesystem;
using cvc_test::LocalHttpServer;
using steady = std::chrono::steady_clock;

fs::path repo() { return fs::path(CVC_REPO_DIR); }
fs::path ariadne_dir() { return repo() / "src" / "cvc" / "ariadne"; }
fs::path mmcif_dir() { return repo() / "src" / "cvc" / "tests" / "data" / "mmcif"; }
fs::path cif_1grl() { return mmcif_dir() / "1grl_a.cif"; }
fs::path pdb_1grl() { return mmcif_dir() / "1grl_a.pdb"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

#define NEEDS_COMPONENT()                                                                          \
  if (!have_yaml())                                                                                \
    GTEST_SKIP() << "libcvc built without yaml-cpp";                                               \
  if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "rcsb.ari"))                     \
  GTEST_SKIP() << "component sources not found"

std::string slurp(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// %XX and + decoded.
std::string url_decode(const std::string &s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      out += s[i] == '+' ? ' ' : s[i];
    }
  }
  return out;
}

// The query parameter NAME of a request target ("/search?json=..."), decoded.
std::string param(const std::string &target, const std::string &name) {
  const std::size_t q = target.find('?');
  if (q == std::string::npos)
    return std::string();
  std::size_t at = q + 1;
  while (at < target.size()) {
    std::size_t end = target.find('&', at);
    if (end == std::string::npos)
      end = target.size();
    const std::string kv = target.substr(at, end - at);
    const std::size_t eq = kv.find('=');
    if (eq != std::string::npos && kv.substr(0, eq) == name)
      return url_decode(kv.substr(eq + 1));
    at = end + 1;
  }
  return std::string();
}

int json_int(const std::string &json, const std::string &key) {
  std::smatch m;
  return std::regex_search(json, m, std::regex("\"" + key + "\"\\s*:\\s*(\\d+)"))
             ? std::stoi(m[1].str())
             : -1;
}

// The entries the stand-in knows: 8GLV has mmCIF only, 1PCQ is NMR (no resolution).
struct Entry {
  std::string id, method, resolution;
  int atoms;
};
const std::vector<Entry> kEntries = {
    {"1GRL", "X-RAY DIFFRACTION", "[2.8]", 23996},
    {"1AON", "X-RAY DIFFRACTION", "[3.0]", 58884},
    {"8GLV", "ELECTRON MICROSCOPY", "[3.1]", 3968189},
    {"1KP8", "X-RAY DIFFRACTION", "[2.0]", 26993},
    {"1PCQ", "SOLUTION NMR", "null", 1503},
};

// 8GLV's file, as far as the test needs it: three atoms of its first residues, in chains with
// two-character ids (a PDB-format file can't hold them; that is why it has none).
const char *const k8glvCif =
    "data_8GLV\n"
    "_entry.id 8GLV\n"
    "_struct.title '96-nm repeat unit of doublet microtubules from Chlamydomonas reinhardtii "
    "flagella'\n"
    "loop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
    "_atom_site.label_atom_id\n_atom_site.label_alt_id\n_atom_site.label_comp_id\n"
    "_atom_site.label_asym_id\n_atom_site.label_entity_id\n_atom_site.label_seq_id\n"
    "_atom_site.pdbx_PDB_ins_code\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
    "_atom_site.occupancy\n_atom_site.B_iso_or_equiv\n_atom_site.pdbx_formal_charge\n"
    "_atom_site.auth_seq_id\n_atom_site.auth_comp_id\n_atom_site.auth_asym_id\n"
    "_atom_site.auth_atom_id\n_atom_site.pdbx_PDB_model_num\n"
    "ATOM 1 N N . MET A 1 1 ? 666.621 678.499 731.806 1.00 114.83 ? 1 MET 0A N 1\n"
    "ATOM 2 C CA . MET A 1 1 ? 667.739 678.845 730.938 1.00 114.83 ? 1 MET 0A CA 1\n"
    "ATOM 3 N N . MET B 1 1 ? 646.621 678.499 731.806 1.00 114.83 ? 1 MET 0B N 1\n";

// What "chaperonin" finds, in order.
const std::vector<std::string> kChaperonin = {"1GRL", "1AON", "8GLV", "1KP8", "1PCQ"};

std::string entry_json(const Entry &e) {
  return "{\"rcsb_id\":\"" + e.id + "\",\"struct\":{\"title\":\"Title of " + e.id +
         "\"},\"exptl\":[{\"method\":\"" + e.method +
         "\"}],\"rcsb_entry_info\":{\"resolution_combined\":" + e.resolution +
         ",\"deposited_atom_count\":" + std::to_string(e.atoms) +
         "},\"rcsb_accession_info\":{\"initial_release_date\":\"1995-10-15T00:00:00Z\"}}";
}

// RCSB's three services, as far as the component uses them.
LocalHttpServer::Handler rcsb_stand_in(std::string cif) {
  return [cif = std::move(cif)](const LocalHttpServer::Request &req) {
    const std::string path = req.target.substr(0, req.target.find('?'));
    const std::vector<std::string> json = {"Content-Type: application/json"};
    if (req.method != "GET")
      return LocalHttpServer::Reply{405, {}, ""};
    if (path == "/search") {
      const std::string q = param(req.target, "json");
      if (q.find("\"broken\"") != std::string::npos)
        return LocalHttpServer::Reply{500, {}, "down"};
      if (q.find("\"chaperonin\"") == std::string::npos)
        return LocalHttpServer::Reply{204, {}, ""};
      const int start = json_int(q, "start"), rows = json_int(q, "rows");
      std::string set;
      for (int i = start; i >= 0 && i < start + rows && i < static_cast<int>(kChaperonin.size());
           ++i)
        set += std::string(set.empty() ? "" : ",") + "{\"identifier\":\"" + kChaperonin[i] +
               "\",\"score\":1.0}";
      return LocalHttpServer::Reply{
          200, json,
          "{\"query_id\":\"q\",\"result_type\":\"entry\",\"total_count\":" +
              std::to_string(kChaperonin.size()) + ",\"result_set\":[" + set + "]}"};
    }
    if (path == "/graphql") {
      const std::string q = param(req.target, "query");
      std::string entries;
      const std::regex id("\"([0-9A-Z]{4})\"");
      for (auto it = std::sregex_iterator(q.begin(), q.end(), id); it != std::sregex_iterator();
           ++it)
        for (const Entry &e : kEntries)
          if (e.id == (*it)[1].str())
            entries += (entries.empty() ? "" : ",") + entry_json(e);
      return LocalHttpServer::Reply{200, json, "{\"data\":{\"entries\":[" + entries + "]}}"};
    }
    if (path == "/files/1GRL.cif")
      return LocalHttpServer::Reply{200, {"Content-Type: text/plain"}, cif};
    if (path == "/files/8GLV.cif")
      return LocalHttpServer::Reply{200, {"Content-Type: text/plain"}, k8glvCif};
    return LocalHttpServer::Reply{404, {}, ""};
  };
}

// A backend that draws nothing and clicks the button named `click` once.
struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
  cvc::ariadne::Capabilities capabilities() const override {
    cvc::ariadne::Capabilities c;
    c.windows = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const cvc::ariadne::Size &, float,
                    bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const cvc::ariadne::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *l) override {
    if (click == l) {
      click.clear();
      return true;
    }
    return false;
  }
  bool menu_item_action(const char *) override { return false; }
  cvc::ariadne::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  cvc::ariadne::BoolEdit checkbox(const char *, bool) override { return {}; }
  cvc::ariadne::IntEdit slider_int(const char *, const char *, int, int, int) override {
    return {};
  }
  cvc::ariadne::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                         const char *) override {
    return {};
  }
  cvc::ariadne::IndexEdit combo(const char *, int, const std::vector<std::string> &) override {
    return {};
  }
  cvc::ariadne::StringEdit input_text(const char *, const char *, const std::string &,
                                      bool) override {
    return {};
  }
};

// One app running the component headless, as component_run.ari has it: its keys under ui.rc.pdb,
// the opened entry loaded into the dataset ui.rc.data.mol. With a server, the network is on for
// its origin alone and the component's urls point at it.
struct RcsbRun {
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::vector<std::string> load_warnings;

  explicit RcsbRun(const LocalHttpServer *server) {
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui.rc");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    if (server) {
      cvc::ariadne::NetHostConfig c;
      c.enabled = true;
      c.allow = {server->origin()};
      EXPECT_EQ(art->enable_net(c), "");
    }
    load_warnings = art->load(
        (repo() / "src" / "cvc" / "tests" / "data" / "mol_rcsb" / "component_run.ari").string());
    if (server) {
      set("urls.search", server->url("/search"));
      set("urls.data", server->url("/graphql"));
      set("urls.files", server->url("/files"));
    }
  }
  ~RcsbRun() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  std::string at(const std::string &k) { return app.root()("ui.rc.pdb." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui.rc.pdb." + k).value(v); }
  cvc::state *dataset(const std::string &k) {
    const std::string store = art->data_store()->resolve("ui.rc.data.mol");
    return store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
  }
  std::string dataset_value(const std::string &k) {
    cvc::state *s = dataset(k);
    return s ? s->value() : std::string();
  }
  // Frames until the dataset holds a molecule of `atoms` atoms, or its load failed.
  bool loads(std::size_t atoms) {
    return until(
        [&] {
          const std::string s = dataset_value("status");
          return s == "error" ||
                 (s == "ready" && dataset_value("molecule") == std::to_string(atoms));
        },
        60.0);
  }
  std::shared_ptr<const cvc::mol::molecule> molecule() {
    cvc::state *m = dataset("molecule");
    return m ? boost::any_cast<std::shared_ptr<const cvc::mol::molecule>>(m->data()) : nullptr;
  }
  void frame() {
    art->runtime().render();
    art->drain();
  }
  // Click LABEL, then frames until the status is no longer what it was (the search parks at its
  // requests: the reply comes back on a later frame) and nothing is out.
  bool click(const std::string &label, double seconds = 30.0) {
    const std::string before = at("status") + "#" + at("seq") + "#" + at("open.n");
    be.click = label;
    return until(
        [&] {
          return be.click.empty() && at("busy") != "1" &&
                 at("status") + "#" + at("seq") + "#" + at("open.n") != before;
        },
        seconds);
  }
  template <class F> bool until(F done, double seconds) {
    const auto t0 = steady::now();
    while (std::chrono::duration<double>(steady::now() - t0).count() < seconds) {
      frame();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  std::vector<std::string> hits() {
    std::vector<std::string> ids;
    const int n = at("hits").empty() ? 0 : std::stoi(at("hits"));
    for (int i = 0; i < n; ++i)
      ids.push_back(at("hits." + std::to_string(i) + ".rcsb_id"));
    return ids;
  }
};

std::size_t count_path(const LocalHttpServer &server, const std::string &path) {
  std::size_t n = 0;
  for (const LocalHttpServer::Request &r : server.requests())
    n += r.target.rfind(path, 0) == 0;
  return n;
}

} // namespace

// The unit loads as a window, bare and with every arg, where the host has the network verbs.
TEST(RcsbComponent, LoadsClean) {
  NEEDS_COMPONENT();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  cvc::ariadne::register_net_intrinsics(app);
  for (const char *args : {"", "\n    args: { job: app.pdb, data: mol, title: PDB, id: pdb }"}) {
    const cvc::ariadne::LoadResult r =
        cvc::ariadne::load_string(app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                                                   "import: cvc://components/mol/rcsb.ari\n"
                                                   "windows:\n  - include: rcsb") +
                                           args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

// A word search a page at a time, an entry with no PDB-format file opened from its mmCIF file, a
// PDB ID looked up without a search, and Open loading each entry's mmCIF file into the dataset the
// document names.
TEST(RcsbComponent, SearchesPagesAndOpensIntoTheDataset) {
  NEEDS_COMPONENT();
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  const std::string cif = slurp(cif_1grl());
  ASSERT_FALSE(cif.empty()) << cif_1grl().string();
  LocalHttpServer server(rcsb_stand_in(cif));
  RcsbRun run(&server);
  for (const std::string &w : run.load_warnings)
    ADD_FAILURE() << "load: " << w;

  // Nothing typed: no request.
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_NE(run.at("status").find("Type a PDB ID"), std::string::npos) << run.at("status");
  EXPECT_TRUE(server.requests().empty());

  // Words: the Search API, two a page, every entry (not only those with a PDB-format file); then
  // the page's entries from the data service, in the search's order.
  run.set("page", "2");
  run.set("query", "chaperonin");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_EQ(run.at("status"), "5 entries; 1-2 shown");
  EXPECT_EQ(run.hits(), (std::vector<std::string>{"1GRL", "1AON"}));
  EXPECT_EQ(run.at("total"), "5");
  EXPECT_EQ(run.at("start"), "0");
  EXPECT_EQ(run.at("selected"), "");
  EXPECT_EQ(run.at("hits.0.struct.title"), "Title of 1GRL");
  EXPECT_EQ(run.at("hits.0.exptl.0.method"), "X-RAY DIFFRACTION");
  EXPECT_EQ(run.at("hits.0.rcsb_entry_info.deposited_atom_count"), "23996");
  ASSERT_EQ(count_path(server, "/search"), 1u);
  const std::string search = param(server.requests().front().target, "json");
  EXPECT_NE(search.find("full_text"), std::string::npos) << search;
  EXPECT_EQ(search.find("pdb_format_compatible"), std::string::npos) << search;
  EXPECT_EQ(json_int(search, "rows"), 2) << search;
  EXPECT_EQ(count_path(server, "/graphql"), 1u);

  // The next page, then the last (one entry), then back.
  ASSERT_TRUE(run.click("Next >")) << run.at("status");
  EXPECT_EQ(run.at("status"), "5 entries; 3-4 shown");
  EXPECT_EQ(run.hits(), (std::vector<std::string>{"8GLV", "1KP8"}));
  ASSERT_TRUE(run.click("Next >")) << run.at("status");
  EXPECT_EQ(run.at("status"), "5 entries; 5-5 shown");
  EXPECT_EQ(run.hits(), (std::vector<std::string>{"1PCQ"}));
  EXPECT_EQ(run.at("selected"), "1PCQ") << "a page of one selects it";
  ASSERT_TRUE(run.click("< Prev")) << run.at("status");
  EXPECT_EQ(run.at("start"), "2");

  // 8GLV has no PDB-format file: it opens from its mmCIF file, chain ids of two characters and
  // all.
  run.set("selected", "8GLV");
  ASSERT_TRUE(run.click("Open")) << run.at("status");
  EXPECT_EQ(run.at("status"), "Opened 8GLV");
  EXPECT_EQ(run.at("open.id"), "8GLV");
  EXPECT_EQ(run.at("open.url"), server.url("/files/8GLV.cif"));
  EXPECT_EQ(run.at("open.n"), "1");
  ASSERT_TRUE(run.loads(3)) << run.dataset_value("status") << ": " << run.dataset_value("error");
  ASSERT_EQ(run.dataset_value("status"), "ready") << run.dataset_value("error");
  const auto glv = run.molecule();
  ASSERT_TRUE(glv);
  EXPECT_EQ(glv->id, "8GLV");
  // Chains "0A" and "0B" stay two chains (mmcif_test checks how a long name is kept).
  ASSERT_EQ(glv->atoms.size(), 3u);
  EXPECT_EQ(glv->atoms.at(0).chain, glv->atoms.at(1).chain);
  EXPECT_NE(glv->atoms.at(0).chain, glv->atoms.at(2).chain);
  EXPECT_EQ(count_path(server, "/files/8GLV.cif"), 1u);

  // A PDB ID: looked up at the data service, no search; the one entry selected.
  const std::size_t searches = count_path(server, "/search");
  run.set("query", "1grl");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_EQ(run.at("status"), "1GRL: Title of 1GRL");
  EXPECT_EQ(run.hits(), (std::vector<std::string>{"1GRL"}));
  EXPECT_EQ(run.at("selected"), "1GRL");
  EXPECT_EQ(count_path(server, "/search"), searches);

  // Open: the file into data.mol, decoded as a molecule; open.* say what was opened.
  ASSERT_TRUE(run.click("Open")) << run.at("status");
  EXPECT_EQ(run.at("open.id"), "1GRL");
  EXPECT_EQ(run.at("open.title"), "Title of 1GRL");
  EXPECT_EQ(run.at("open.url"), server.url("/files/1GRL.cif"));
  EXPECT_EQ(run.at("open.n"), "2");
  cvc::app reader;
  const cvc::mol::molecule want = cvc::mol::read_molecule(reader, cif_1grl().string());
  ASSERT_TRUE(run.loads(want.atoms.size()))
      << run.dataset_value("status") << ": " << run.dataset_value("error");
  ASSERT_EQ(run.dataset_value("status"), "ready") << run.dataset_value("error");
  const auto grl = run.molecule();
  ASSERT_TRUE(grl);
  EXPECT_EQ(grl->id, "1GRL");
  EXPECT_EQ(grl->structures.size(), want.structures.size());
  // The same molecule its PDB-format file reads to (mmcif_test checks it field by field).
  const cvc::mol::molecule pdb = cvc::mol::read_molecule(reader, pdb_1grl().string());
  EXPECT_EQ(grl->atoms.size(), pdb.atoms.size());
  EXPECT_EQ(grl->structures.size(), pdb.structures.size());
  EXPECT_EQ(count_path(server, "/files/1GRL.cif"), 1u);
  EXPECT_EQ(count_path(server, "/files/1GRL.pdb"), 0u);
}

// An ID the data service does not know, words with no entries, and a service that fails: each
// said in the status, with nothing left out.
TEST(RcsbComponent, SaysWhatWasNotFoundAndWhatFailed) {
  NEEDS_COMPONENT();
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer server(rcsb_stand_in(""));
  RcsbRun run(&server);
  run.set("query", "9zzz");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_EQ(run.at("status"), "No entry 9ZZZ");
  EXPECT_EQ(run.at("hits"), "0");
  run.set("query", "nothing at all");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_EQ(run.at("status"), "No entries for nothing at all");
  EXPECT_EQ(run.at("hits"), "0");
  run.set("query", "broken");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_EQ(run.at("status"), "The search answered HTTP 500");
  EXPECT_EQ(run.at("error"), "The search answered HTTP 500");
  EXPECT_EQ(run.at("busy"), "0");
}

// Without the network the window says how to turn it on, and nothing is sent.
TEST(RcsbComponent, SaysTheNetworkIsOff) {
  NEEDS_COMPONENT();
  RcsbRun run(nullptr);
  run.set("query", "1grl");
  ASSERT_TRUE(run.click("Search")) << run.at("status");
  EXPECT_NE(run.at("status").find("The network is off"), std::string::npos) << run.at("status");
  EXPECT_NE(run.at("status").find("--net-allow https://search.rcsb.org"), std::string::npos);
  EXPECT_EQ(run.at("hits"), "");
}

// Two apps, each with the component, search at once, their frames interleaved: each gets its own
// results (nothing is shared between the apps).
TEST(RcsbComponent, TwoAppsAtOnce) {
  NEEDS_COMPONENT();
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer server(rcsb_stand_in(""));
  RcsbRun a(&server), b(&server);
  a.set("query", "1kp8");
  b.set("query", "chaperonin");
  a.be.click = "Search";
  b.be.click = "Search";
  const auto done = [](RcsbRun &r) { return r.be.click.empty() && r.at("total") != ""; };
  const auto t0 = steady::now();
  while ((!done(a) || !done(b)) &&
         std::chrono::duration<double>(steady::now() - t0).count() < 30.0) {
    a.frame();
    b.frame();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(done(a)) << a.at("status");
  ASSERT_TRUE(done(b)) << b.at("status");
  EXPECT_EQ(a.hits(), (std::vector<std::string>{"1KP8"}));
  EXPECT_EQ(a.at("status"), "1KP8: Title of 1KP8");
  EXPECT_EQ(b.at("total"), "5");
  EXPECT_EQ(b.hits().size(), 5u) << "25 a page by default";
}
