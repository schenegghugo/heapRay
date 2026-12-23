// Stands in for clangd, with bad manners on demand: fake_clangd late|split|broken|dies|empty
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "heapray/json.hpp"

using heapray::Json;

int main(int argc, char** argv) {
    const std::string manner = argc > 1 ? argv[1] : "";
    auto say = [&](const Json& j) {
        const std::string body = j.write(), all = "Content-Type: x\r\ncontent-length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        if (manner == "split") {
            for (char c : all) {
                if (::write(1, &c, 1) != 1) std::exit(1);
                ::usleep(100);
            }
        } else if (::write(1, all.data(), all.size()) < 0) {
            std::exit(1);
        }
    };
    for (std::string line; std::getline(std::cin, line);) {
        const size_t size = std::strtoul(line.substr(line.find(':') + 1).c_str(), nullptr, 10);
        std::getline(std::cin, line);   // the empty line
        std::string body(size, 0);
        std::cin.read(body.data(), std::streamsize(size));
        Json m;
        if (!Json::read(body, m)) return 1;
        const std::string method = m["method"].string();
        if (!m.has("id")) continue;
        Json result;
        if (method == "initialize") {
            result = Json::object({{"capabilities", Json::object()}});
        } else if (manner == "late") {
            ::usleep(150000);
        } else if (manner == "broken") {
            std::cout << "no header at all\r\n\r\n{" << std::flush;
            continue;
        } else if (manner == "dies") {
            return 1;
        }
        if (method == "textDocument/completion" && manner != "empty") {   // the name tells what was asked
            const Json at = m["params"]["position"];
            const Json range = Json::object({{"start", at}, {"end", at}});
            const std::string name = "at_" + std::to_string(int(at["line"].number())) + "_" + std::to_string(int(at["character"].number()));
            result = Json::object({{"items", Json::array({Json::object({{"kind", 2}, {"label", name}, {"textEdit", Json::object({{"newText", name}, {"range", range}})}, {"detail", "int"}}),
                                                          Json::object({{"kind", 1}, {"label", "only_a_word"}}), Json::object(), Json(3)})}});
        }
        if (manner == "empty" && method != "initialize") {
            say(Json::object({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"error", Json::object({{"code", -1}, {"message", "no"}})}}));
            continue;
        }
        say(Json::object({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"result", result}}));
    }
}
