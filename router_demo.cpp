#include <cctype>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

// Virtual Router Simulator (C++17)
// User-space control-plane simulator: connected + static IPv4 routes only.
// No packet forwarding, kernel routing, privileged access, or third-party libraries.

namespace {

// ------------------------------ Minimal JSON parser ------------------------------
// Deliberately self-contained so the project builds without downloading json.hpp.
// It supports the JSON types used by this project and rejects malformed input clearly.

struct Json {
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;
    using Value = std::variant<std::nullptr_t, bool, std::int64_t, double,
                               std::string, Array, Object>;
    Value value;

    Json() : value(nullptr) {}
    explicit Json(bool v) : value(v) {}
    explicit Json(std::int64_t v) : value(v) {}
    explicit Json(double v) : value(v) {}
    explicit Json(std::string v) : value(std::move(v)) {}
    explicit Json(Array v) : value(std::move(v)) {}
    explicit Json(Object v) : value(std::move(v)) {}

    bool isNull() const { return std::holds_alternative<std::nullptr_t>(value); }
    bool isBool() const { return std::holds_alternative<bool>(value); }
    bool isInt() const { return std::holds_alternative<std::int64_t>(value); }
    bool isNumber() const { return isInt() || std::holds_alternative<double>(value); }
    bool isString() const { return std::holds_alternative<std::string>(value); }
    bool isArray() const { return std::holds_alternative<Array>(value); }
    bool isObject() const { return std::holds_alternative<Object>(value); }

    const std::string& asString(const std::string& where) const {
        if (!isString()) throw std::runtime_error(where + " must be a string");
        return std::get<std::string>(value);
    }
    const Array& asArray(const std::string& where) const {
        if (!isArray()) throw std::runtime_error(where + " must be an array");
        return std::get<Array>(value);
    }
    const Object& asObject(const std::string& where) const {
        if (!isObject()) throw std::runtime_error(where + " must be an object");
        return std::get<Object>(value);
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : input_(input) {}

    Json parse() {
        skipWhitespace();
        Json result = parseValue();
        skipWhitespace();
        if (pos_ != input_.size()) fail("unexpected characters after JSON value");
        return result;
    }

private:
    const std::string& input_;
    std::size_t pos_ = 0;

    [[noreturn]] void fail(const std::string& message) const {
        throw std::runtime_error("JSON parse error at byte " + std::to_string(pos_) + ": " + message);
    }

    void skipWhitespace() {
        while (pos_ < input_.size() &&
               (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                input_[pos_] == '\n' || input_[pos_] == '\r')) {
            ++pos_;
        }
    }

    bool consume(char c) {
        if (pos_ < input_.size() && input_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    void expect(char c) {
        if (!consume(c)) fail(std::string("expected '") + c + "'");
    }

    Json parseValue() {
        skipWhitespace();
        if (pos_ >= input_.size()) fail("unexpected end of input");
        const char c = input_[pos_];
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') return Json(parseString());
        if (c == 't') { parseLiteral("true"); return Json(true); }
        if (c == 'f') { parseLiteral("false"); return Json(false); }
        if (c == 'n') { parseLiteral("null"); return Json(); }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        fail("unexpected token");
    }

    void parseLiteral(const std::string& literal) {
        if (input_.compare(pos_, literal.size(), literal) != 0) fail("invalid literal");
        pos_ += literal.size();
    }

    static void appendUtf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::uint32_t parseHex4() {
        if (pos_ + 4 > input_.size()) fail("incomplete Unicode escape");
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<std::uint32_t>(c - 'A' + 10);
            else fail("invalid hexadecimal digit in Unicode escape");
        }
        return value;
    }

    std::string parseString() {
        expect('"');
        std::string out;
        while (pos_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') return out;
            if (c < 0x20) fail("unescaped control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) fail("incomplete escape sequence");
            const char escaped = input_[pos_++];
            switch (escaped) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = parseHex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u')
                            fail("high surrogate is missing its low surrogate");
                        pos_ += 2;
                        const std::uint32_t low = parseHex4();
                        if (low < 0xDC00 || low > 0xDFFF) fail("invalid low surrogate");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        fail("unexpected low surrogate");
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: fail("invalid string escape");
            }
        }
        fail("unterminated string");
    }

    Json parseNumber() {
        const std::size_t start = pos_;
        consume('-');
        if (consume('0')) {
            // A leading zero is valid only when the integer portion is exactly zero.
            if (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9')
                fail("leading zero in number");
        } else {
            if (pos_ >= input_.size() || input_[pos_] < '1' || input_[pos_] > '9')
                fail("invalid number");
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        }
        bool isFloating = false;
        if (consume('.')) {
            isFloating = true;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9')
                fail("fraction requires at least one digit");
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        }
        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            isFloating = true;
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9')
                fail("exponent requires at least one digit");
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') ++pos_;
        }
        const std::string token = input_.substr(start, pos_ - start);
        if (!isFloating) {
            try {
                std::size_t used = 0;
                const long long n = std::stoll(token, &used);
                if (used == token.size()) return Json(static_cast<std::int64_t>(n));
            } catch (...) {
                // Preserve large/unsupported numeric values as a double; integer-only
                // configuration fields will reject a non-integral or out-of-range value.
            }
        }
        char* end = nullptr;
        const double d = std::strtod(token.c_str(), &end);
        if (end == nullptr || *end != '\0' || !std::isfinite(d)) fail("number is out of range");
        return Json(d);
    }

    Json parseArray() {
        expect('[');
        skipWhitespace();
        Json::Array items;
        if (consume(']')) return Json(std::move(items));
        while (true) {
            items.push_back(parseValue());
            skipWhitespace();
            if (consume(']')) break;
            expect(',');
            skipWhitespace();
        }
        return Json(std::move(items));
    }

    Json parseObject() {
        expect('{');
        skipWhitespace();
        Json::Object members;
        if (consume('}')) return Json(std::move(members));
        while (true) {
            if (pos_ >= input_.size() || input_[pos_] != '"') fail("object key must be a string");
            std::string key = parseString();
            skipWhitespace();
            expect(':');
            Json value = parseValue();
            if (!members.emplace(key, std::move(value)).second)
                fail("duplicate object key '" + key + "'");
            skipWhitespace();
            if (consume('}')) break;
            expect(',');
            skipWhitespace();
        }
        return Json(std::move(members));
    }
};

Json readJsonFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open '" + path.string() + "'");
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) throw std::runtime_error("failed while reading '" + path.string() + "'");
    try {
        return JsonParser(buffer.str()).parse();
    } catch (const std::exception& e) {
        throw std::runtime_error(path.string() + ": " + e.what());
    }
}

const Json* findField(const Json& object, const std::string& key) {
    if (!object.isObject()) return nullptr;
    const auto& members = std::get<Json::Object>(object.value);
    const auto it = members.find(key);
    return it == members.end() ? nullptr : &it->second;
}

const Json& requireField(const Json& object, const std::string& key, const std::string& where) {
    const Json* value = findField(object, key);
    if (value == nullptr) throw std::runtime_error(where + " is missing required field '" + key + "'");
    return *value;
}

std::string getString(const Json& object, const std::string& key, const std::string& where) {
    return requireField(object, key, where).asString(where + "." + key);
}

std::optional<std::string> optionalString(const Json& object, const std::string& key,
                                          const std::string& where) {
    const Json* value = findField(object, key);
    if (value == nullptr || value->isNull()) return std::nullopt;
    return value->asString(where + "." + key);
}

std::int64_t asInteger(const Json& value, const std::string& where) {
    if (value.isInt()) return std::get<std::int64_t>(value.value);
    if (std::holds_alternative<double>(value.value)) {
        const double d = std::get<double>(value.value);
        if (std::floor(d) == d && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            return static_cast<std::int64_t>(d);
        }
    }
    throw std::runtime_error(where + " must be an integer");
}

std::int64_t getInteger(const Json& object, const std::string& key,
                        const std::string& where, std::int64_t defaultValue) {
    const Json* value = findField(object, key);
    return value == nullptr || value->isNull() ? defaultValue : asInteger(*value, where + "." + key);
}

std::string lowerCopy(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool parseState(const std::string& state, const std::string& where) {
    const std::string normalized = lowerCopy(state);
    if (normalized == "up") return true;
    if (normalized == "down") return false;
    throw std::runtime_error(where + " must be 'up' or 'down'");
}

// -------------------------------- IPv4 utilities ---------------------------------

std::uint32_t parseIPv4(const std::string& text) {
    std::uint32_t result = 0;
    std::size_t pos = 0;
    for (int octet = 0; octet < 4; ++octet) {
        const std::size_t start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
        if (start == pos) throw std::runtime_error("invalid IPv4 address '" + text + "'");
        unsigned int value = 0;
        try {
            const std::string part = text.substr(start, pos - start);
            std::size_t used = 0;
            const unsigned long parsed = std::stoul(part, &used);
            if (used != part.size() || parsed > 255) throw std::runtime_error("range");
            value = static_cast<unsigned int>(parsed);
        } catch (...) {
            throw std::runtime_error("invalid IPv4 octet in '" + text + "'");
        }
        result = (result << 8) | value;
        if (octet < 3) {
            if (pos >= text.size() || text[pos] != '.')
                throw std::runtime_error("invalid IPv4 address '" + text + "'");
            ++pos;
        }
    }
    if (pos != text.size()) throw std::runtime_error("invalid IPv4 address '" + text + "'");
    return result;
}

std::string formatIPv4(std::uint32_t ip) {
    std::ostringstream out;
    out << ((ip >> 24) & 0xFF) << '.' << ((ip >> 16) & 0xFF) << '.'
        << ((ip >> 8) & 0xFF) << '.' << (ip & 0xFF);
    return out.str();
}

std::uint32_t maskForPrefix(int length) {
    if (length == 0) return 0;
    return 0xFFFFFFFFu << (32 - length);
}

struct Prefix {
    std::uint32_t network = 0;
    int length = 0;

    bool contains(std::uint32_t ip) const {
        const std::uint32_t mask = maskForPrefix(length);
        return (ip & mask) == network;
    }
    std::string toString() const { return formatIPv4(network) + "/" + std::to_string(length); }
};

Prefix parsePrefix(const std::string& cidr, const std::string& where) {
    const std::size_t slash = cidr.find('/');
    if (slash == std::string::npos || cidr.find('/', slash + 1) != std::string::npos)
        throw std::runtime_error(where + " must be an IPv4 prefix in address/length form");
    const std::uint32_t address = parseIPv4(cidr.substr(0, slash));
    const std::string lengthText = cidr.substr(slash + 1);
    if (lengthText.empty()) throw std::runtime_error(where + " has an empty prefix length");
    int length = -1;
    try {
        std::size_t used = 0;
        length = std::stoi(lengthText, &used);
        if (used != lengthText.size()) throw std::runtime_error("invalid");
    } catch (...) {
        throw std::runtime_error(where + " has an invalid prefix length");
    }
    if (length < 0 || length > 32)
        throw std::runtime_error(where + " prefix length must be between 0 and 32");
    const std::uint32_t mask = maskForPrefix(length);
    return Prefix{address & mask, length};
}

// -------------------------------- Router model -----------------------------------

struct Interface {
    std::string name;
    std::uint32_t address = 0;
    Prefix connectedPrefix;
    bool adminUp = false;
    bool operUp = false;
    std::int64_t rxPackets = 0;
    std::int64_t txPackets = 0;
    std::int64_t rxBytes = 0;
    std::int64_t txBytes = 0;
    std::int64_t drops = 0;
    std::int64_t errors = 0;

    bool isUp() const { return adminUp && operUp; }
};

struct StaticRoute {
    Prefix prefix;
    std::optional<std::uint32_t> nextHop;
    std::string egressInterface;
    int preference = 1;
};

enum class RouteKind { Connected, Static };

struct Route {
    Prefix prefix;
    RouteKind kind = RouteKind::Connected;
    int preference = 0;
    std::string egressInterface;
    std::optional<std::uint32_t> nextHop;
};

struct InactiveRoute {
    Prefix prefix;
    std::string reason;
};

std::string routeKindName(RouteKind kind) {
    return kind == RouteKind::Connected ? "connected" : "static";
}

bool routeComesBefore(const Route& a, const Route& b) {
    if (a.prefix.length != b.prefix.length) return a.prefix.length > b.prefix.length;
    if (a.preference != b.preference) return a.preference < b.preference;
    if (a.kind != b.kind) return a.kind == RouteKind::Connected;
    if (a.prefix.network != b.prefix.network) return a.prefix.network < b.prefix.network;
    if (a.egressInterface != b.egressInterface) return a.egressInterface < b.egressInterface;
    return a.nextHop.value_or(0) < b.nextHop.value_or(0);
}

class Router {
public:
    std::vector<Interface> interfaces;
    std::vector<StaticRoute> configuredStaticRoutes;
    std::vector<Route> activeRoutes;
    std::vector<InactiveRoute> inactiveRoutes;

    Interface* findInterface(const std::string& name) {
        for (auto& iface : interfaces) if (iface.name == name) return &iface;
        return nullptr;
    }
    const Interface* findInterface(const std::string& name) const {
        for (const auto& iface : interfaces) if (iface.name == name) return &iface;
        return nullptr;
    }

    void rebuild() {
        activeRoutes.clear();
        inactiveRoutes.clear();

        // 1) Derive connected routes only from interfaces whose admin and oper states are UP.
        for (const auto& iface : interfaces) {
            if (!iface.isUp()) continue;
            Route route;
            route.prefix = iface.connectedPrefix;
            route.kind = RouteKind::Connected;
            route.preference = 0; // Connected wins only if prefix length is also equal.
            route.egressInterface = iface.name;
            activeRoutes.push_back(route);
        }

        // 2) Resolve static routes against currently active interfaces / connected routes.
        for (const auto& configured : configuredStaticRoutes) {
            Route route;
            route.prefix = configured.prefix;
            route.kind = RouteKind::Static;
            route.preference = configured.preference;

            if (configured.nextHop.has_value()) {
                const Route* bestConnected = nullptr;
                for (const auto& candidate : activeRoutes) {
                    if (candidate.kind != RouteKind::Connected || !candidate.prefix.contains(*configured.nextHop))
                        continue;
                    if (bestConnected == nullptr || candidate.prefix.length > bestConnected->prefix.length)
                        bestConnected = &candidate;
                }
                if (bestConnected == nullptr) {
                    inactiveRoutes.push_back({configured.prefix,
                        "next hop " + formatIPv4(*configured.nextHop) +
                        " is not reachable through an UP connected interface"});
                    continue;
                }
                route.nextHop = configured.nextHop;
                route.egressInterface = bestConnected->egressInterface;
            } else {
                const Interface* iface = findInterface(configured.egressInterface);
                if (iface == nullptr) {
                    inactiveRoutes.push_back({configured.prefix,
                        "egress interface '" + configured.egressInterface + "' does not exist"});
                    continue;
                }
                if (!iface->isUp()) {
                    inactiveRoutes.push_back({configured.prefix,
                        "egress interface '" + configured.egressInterface + "' is not UP"});
                    continue;
                }
                route.egressInterface = configured.egressInterface;
            }
            activeRoutes.push_back(route);
        }

        std::stable_sort(activeRoutes.begin(), activeRoutes.end(), routeComesBefore);
    }

    const Route* winningRoute(std::uint32_t destination,
                              std::vector<const Route*>* matching = nullptr) const {
        std::vector<const Route*> candidates;
        for (const auto& route : activeRoutes) {
            if (route.prefix.contains(destination)) candidates.push_back(&route);
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Route* a, const Route* b) { return routeComesBefore(*a, *b); });
        if (matching != nullptr) *matching = candidates;
        return candidates.empty() ? nullptr : candidates.front();
    }
};

StaticRoute parseStaticRoute(const Json& object, const std::string& where) {
    object.asObject(where);
    StaticRoute route;
    route.prefix = parsePrefix(getString(object, "prefix", where), where + ".prefix");
    const auto nextHopText = optionalString(object, "next_hop_ip", where);
    const auto egress = optionalString(object, "egress_interface", where);
    if (nextHopText.has_value() == egress.has_value()) {
        throw std::runtime_error(where + " must contain exactly one of 'next_hop_ip' or 'egress_interface'");
    }
    if (nextHopText) route.nextHop = parseIPv4(*nextHopText);
    if (egress) {
        if (egress->empty()) throw std::runtime_error(where + ".egress_interface cannot be empty");
        route.egressInterface = *egress;
    }
    const std::int64_t preference = getInteger(object, "preference", where, 1);
    if (preference < 0 || preference > std::numeric_limits<int>::max())
        throw std::runtime_error(where + ".preference must be a non-negative 32-bit integer");
    route.preference = static_cast<int>(preference);
    return route;
}

std::vector<Interface> loadInterfaces(const std::filesystem::path& path) {
    const Json root = readJsonFile(path);
    const auto& array = root.asArray(path.string());
    std::vector<Interface> interfaces;
    std::map<std::string, bool> names;
    for (std::size_t i = 0; i < array.size(); ++i) {
        const std::string where = "interfaces[" + std::to_string(i) + "]";
        const Json& item = array[i];
        item.asObject(where);
        Interface iface;
        iface.name = getString(item, "name", where);
        if (iface.name.empty()) throw std::runtime_error(where + ".name cannot be empty");
        if (!names.emplace(iface.name, true).second)
            throw std::runtime_error("duplicate interface name '" + iface.name + "'");
        const std::string cidr = getString(item, "ip_prefix", where);
        const std::size_t slash = cidr.find('/');
        if (slash == std::string::npos) throw std::runtime_error(where + ".ip_prefix must include a prefix length");
        iface.address = parseIPv4(cidr.substr(0, slash));
        iface.connectedPrefix = parsePrefix(cidr, where + ".ip_prefix");
        iface.adminUp = parseState(getString(item, "admin_state", where), where + ".admin_state");
        iface.operUp = parseState(getString(item, "oper_state", where), where + ".oper_state");
        auto counter = [&](const std::string& key) {
            const std::int64_t value = getInteger(item, key, where, 0);
            if (value < 0) throw std::runtime_error(where + "." + key + " cannot be negative");
            return value;
        };
        iface.rxPackets = counter("rx_packets");
        iface.txPackets = counter("tx_packets");
        iface.rxBytes = counter("rx_bytes");
        iface.txBytes = counter("tx_bytes");
        iface.drops = counter("drops");
        iface.errors = counter("errors");
        interfaces.push_back(std::move(iface));
    }
    if (interfaces.empty()) throw std::runtime_error("interfaces.json must contain at least one interface");
    return interfaces;
}

std::vector<StaticRoute> loadStaticRoutes(const std::filesystem::path& path) {
    const Json root = readJsonFile(path);
    const auto& array = root.asArray(path.string());
    std::vector<StaticRoute> routes;
    for (std::size_t i = 0; i < array.size(); ++i) {
        routes.push_back(parseStaticRoute(array[i], "static_routes[" + std::to_string(i) + "]"));
    }
    return routes;
}

Router loadRouter(const std::filesystem::path& inputDir) {
    Router router;
    router.interfaces = loadInterfaces(inputDir / "interfaces.json");
    router.configuredStaticRoutes = loadStaticRoutes(inputDir / "static_routes.json");
    router.rebuild();
    return router;
}

// -------------------------------- CLI rendering ----------------------------------

void printInterfaces(const Router& router) {
    std::cout << "Interface status and counters\n";
    std::cout << std::left << std::setw(12) << "NAME" << std::setw(9) << "STATE"
              << std::setw(9) << "ADMIN" << std::setw(9) << "OPER"
              << std::right << std::setw(13) << "RX_PKTS" << std::setw(13) << "RX_BYTES"
              << std::setw(13) << "TX_PKTS" << std::setw(13) << "TX_BYTES"
              << std::setw(10) << "DROPS" << std::setw(10) << "ERRORS" << '\n';
    std::cout << std::string(110, '-') << '\n';
    for (const auto& iface : router.interfaces) {
        std::cout << std::left << std::setw(12) << iface.name
                  << std::setw(9) << (iface.isUp() ? "UP" : "DOWN")
                  << std::setw(9) << (iface.adminUp ? "UP" : "DOWN")
                  << std::setw(9) << (iface.operUp ? "UP" : "DOWN")
                  << std::right << std::setw(13) << iface.rxPackets
                  << std::setw(13) << iface.rxBytes
                  << std::setw(13) << iface.txPackets
                  << std::setw(13) << iface.txBytes
                  << std::setw(10) << iface.drops
                  << std::setw(10) << iface.errors << '\n';
    }
    std::cout << "STATE is UP only when both admin_state and oper_state are UP.\n";
}

std::string nextHopText(const Route& route) {
    if (route.kind == RouteKind::Connected) return "direct";
    return route.nextHop.has_value() ? formatIPv4(*route.nextHop) : "direct";
}

void printRoutes(const Router& router) {
    std::cout << "Active IPv4 routing table (" << router.activeRoutes.size() << " routes)\n";
    std::cout << std::left << std::setw(20) << "PREFIX" << std::setw(12) << "TYPE"
              << std::setw(10) << "PREF" << std::setw(18) << "NEXT-HOP"
              << "EGRESS\n";
    std::cout << std::string(72, '-') << '\n';
    for (const auto& route : router.activeRoutes) {
        std::cout << std::left << std::setw(20) << route.prefix.toString()
                  << std::setw(12) << routeKindName(route.kind)
                  << std::setw(10) << route.preference
                  << std::setw(18) << nextHopText(route)
                  << route.egressInterface << '\n';
    }
    if (!router.inactiveRoutes.empty()) {
        std::cout << "\nConfigured static routes currently inactive (" << router.inactiveRoutes.size() << "):\n";
        for (const auto& route : router.inactiveRoutes)
            std::cout << "  " << route.prefix.toString() << " - " << route.reason << '\n';
    }
}

void printOneRoute(const Route& route, const std::string& label = "Route") {
    std::cout << label << ": " << route.prefix.toString()
              << " [" << routeKindName(route.kind) << "]"
              << ", preference=" << route.preference
              << ", next-hop=" << nextHopText(route)
              << ", egress=" << route.egressInterface << '\n';
}

int doLookup(const Router& router, const std::string& ipText, bool explain) {
    std::uint32_t destination;
    try {
        destination = parseIPv4(ipText);
    } catch (const std::exception& e) {
        std::cerr << "Invalid destination: " << e.what() << '\n';
        return 1;
    }

    std::vector<const Route*> matches;
    const Route* winner = router.winningRoute(destination, &matches);
    if (!explain) {
        if (winner == nullptr) {
            std::cout << "No route to " << ipText << " (no active route matches).\n";
            return 2;
        }
        printOneRoute(*winner, "Forwarding decision");
        return 0;
    }

    std::cout << "Lookup explanation for destination " << formatIPv4(destination) << "\n";
    if (matches.empty()) {
        std::cout << "Result: FAILED - no active route matches this destination.\n";
        bool showedInactive = false;
        for (const auto& inactive : router.inactiveRoutes) {
            if (inactive.prefix.contains(destination)) {
                std::cout << "  A configured route for " << inactive.prefix.toString()
                          << " is inactive: " << inactive.reason << ".\n";
                showedInactive = true;
            }
        }
        if (!showedInactive) {
            std::cout << "  No configured active connected or static prefix covers this IP;"
                         " no default route is configured.\n";
        }
        return 2;
    }

    std::cout << "Matching active routes, best candidate first:\n";
    for (std::size_t i = 0; i < matches.size(); ++i) {
        printOneRoute(*matches[i], i == 0 ? "  WINNER" : "  candidate");
    }
    printOneRoute(*winner, "Selected route");
    const int longest = winner->prefix.length;
    std::cout << "Why it won: /" << longest << " is the longest matching prefix. "
              << "Longest-prefix match is evaluated before route preference.\n";
    std::size_t equalLength = 0;
    for (const Route* route : matches) if (route->prefix.length == longest) ++equalLength;
    if (equalLength > 1) {
        std::cout << "There are " << equalLength << " matching route(s) at /" << longest
                  << "; the lowest preference value wins among those equal-length routes.\n";
    } else {
        std::cout << "No other matching route has the same prefix length, so preference does not affect this choice.\n";
    }
    std::cout << "Forwarding interface: " << winner->egressInterface << ".\n";
    if (winner->kind == RouteKind::Connected)
        std::cout << "Forwarding type: destination is directly connected; no next-hop IP is configured.\n";
    else if (winner->nextHop)
        std::cout << "Forwarding type: static route via next hop " << formatIPv4(*winner->nextHop) << ".\n";
    else
        std::cout << "Forwarding type: static route directly out the configured egress interface.\n";
    return 0;
}

void printValidation(const Router& router) {
    std::cout << "Configuration loaded successfully.\n";
    std::cout << "Interfaces: " << router.interfaces.size()
              << ", configured static routes: " << router.configuredStaticRoutes.size()
              << ", active routes: " << router.activeRoutes.size() << '\n';
    if (router.inactiveRoutes.empty()) {
        std::cout << "All configured static routes are currently active.\n";
    } else {
        std::cout << "WARNING: " << router.inactiveRoutes.size()
                  << " configured static route(s) are currently inactive:\n";
        for (const auto& inactive : router.inactiveRoutes)
            std::cout << "  " << inactive.prefix.toString() << ": " << inactive.reason << '\n';
    }
}

// -------------------------------- Event handling ---------------------------------

std::string eventTimestamp(const Json& event, std::size_t index) {
    const Json* value = findField(event, "timestamp");
    if (value == nullptr) return "~" + std::to_string(index);
    return value->asString("events[" + std::to_string(index) + "].timestamp");
}

std::vector<Json> loadEvents(const std::filesystem::path& path) {
    const Json root = readJsonFile(path);
    return root.asArray(path.string());
}

void updateCounterIfPresent(const Json& source, const std::string& key,
                            std::int64_t& destination, const std::string& where) {
    const Json* value = findField(source, key);
    if (value == nullptr) return;
    const std::int64_t next = asInteger(*value, where + "." + key);
    if (next < 0) throw std::runtime_error(where + "." + key + " cannot be negative");
    destination = next;
}

bool applyEvent(Router& router, const Json& event, std::size_t index) {
    const std::string where = "events[" + std::to_string(index) + "]";
    try {
        event.asObject(where);
        const std::string type = lowerCopy(getString(event, "type", where));
        const std::string timestamp = eventTimestamp(event, index);
        std::cout << "\n[" << timestamp << "] event " << (index + 1) << ": " << type << '\n';

        if (type == "interface_state") {
            const std::string target = getString(event, "target", where);
            Interface* iface = router.findInterface(target);
            if (iface == nullptr) throw std::runtime_error("unknown interface '" + target + "'");
            const std::string field = optionalString(event, "state_field", where).value_or("oper_state");
            if (field != "oper_state" && field != "admin_state")
                throw std::runtime_error("state_field must be 'oper_state' or 'admin_state'");
            const bool newState = parseState(getString(event, "new_state", where), where + ".new_state");
            bool& state = (field == "admin_state") ? iface->adminUp : iface->operUp;
            const bool oldState = state;
            if (const auto statedOld = optionalString(event, "old_state", where)) {
                const bool expected = parseState(*statedOld, where + ".old_state");
                if (expected != oldState)
                    std::cout << "  WARNING: old_state says " << (expected ? "up" : "down")
                              << " but current " << field << " is " << (oldState ? "up" : "down") << ".\n";
            }
            state = newState;
            std::cout << "  " << target << " " << field << ": "
                      << (oldState ? "UP" : "DOWN") << " -> " << (newState ? "UP" : "DOWN") << '\n';
        } else if (type == "route_add") {
            const Json* nested = findField(event, "route");
            const Json& routeObject = nested == nullptr ? event : *nested;
            StaticRoute route = parseStaticRoute(routeObject, where + ".route");
            router.configuredStaticRoutes.push_back(route);
            std::cout << "  Added configured static route " << route.prefix.toString() << ".\n";
        } else if (type == "route_remove") {
            std::string prefixText;
            if (const auto prefix = optionalString(event, "prefix", where)) prefixText = *prefix;
            else prefixText = getString(event, "target", where);
            const Prefix prefix = parsePrefix(prefixText, where + ".target");
            const auto oldSize = router.configuredStaticRoutes.size();
            router.configuredStaticRoutes.erase(
                std::remove_if(router.configuredStaticRoutes.begin(), router.configuredStaticRoutes.end(),
                    [&](const StaticRoute& route) {
                        return route.prefix.network == prefix.network && route.prefix.length == prefix.length;
                    }), router.configuredStaticRoutes.end());
            const std::size_t removed = oldSize - router.configuredStaticRoutes.size();
            std::cout << "  Removed " << removed << " configured static route(s) for "
                      << prefix.toString() << ".\n";
            if (removed == 0) std::cout << "  NOTE: no matching static route was configured.\n";
        } else if (type == "interface_stats") {
            const std::string target = getString(event, "target", where);
            Interface* iface = router.findInterface(target);
            if (iface == nullptr) throw std::runtime_error("unknown interface '" + target + "'");
            const Json* stats = findField(event, "stats");
            const Json& source = stats == nullptr ? event : *stats;
            source.asObject(where + ".stats");
            const auto oldRx = iface->rxPackets;
            const auto oldTx = iface->txPackets;
            updateCounterIfPresent(source, "rx_packets", iface->rxPackets, where + ".stats");
            updateCounterIfPresent(source, "tx_packets", iface->txPackets, where + ".stats");
            updateCounterIfPresent(source, "rx_bytes", iface->rxBytes, where + ".stats");
            updateCounterIfPresent(source, "tx_bytes", iface->txBytes, where + ".stats");
            updateCounterIfPresent(source, "drops", iface->drops, where + ".stats");
            updateCounterIfPresent(source, "errors", iface->errors, where + ".stats");
            std::cout << "  Updated " << target << " counters (rx_packets " << oldRx << " -> "
                      << iface->rxPackets << ", tx_packets " << oldTx << " -> " << iface->txPackets << ").\n";
        } else {
            throw std::runtime_error("unsupported event type '" + type + "'");
        }

        router.rebuild();
        std::cout << "  Recomputed routing table: " << router.activeRoutes.size()
                  << " active route(s), " << router.inactiveRoutes.size() << " inactive static route(s).\n";
        for (const auto& inactive : router.inactiveRoutes)
            std::cout << "  INACTIVE " << inactive.prefix.toString() << ": " << inactive.reason << '\n';
        return true;
    } catch (const std::exception& e) {
        std::cerr << "  ERROR processing " << where << ": " << e.what() << '\n';
        return false;
    }
}

std::string getOptionValue(int& i, int argc, char* argv[], const std::string& option) {
    if (i + 1 >= argc) throw std::runtime_error("missing value after " + option);
    return argv[++i];
}

void printUsage(const char* program) {
    std::cout
        << "Virtual Router Simulator (IPv4, connected + static routes)\n\n"
        << "Usage:\n"
        << "  " << program << " show-interfaces [--input-dir DIR]\n"
        << "  " << program << " show-routes [--input-dir DIR]\n"
        << "  " << program << " lookup IPv4 [--input-dir DIR]\n"
        << "  " << program << " explain-lookup IPv4 [--input-dir DIR]\n"
        << "  " << program << " validate [--input-dir DIR]\n"
        << "  " << program << " replay-events [--input-dir DIR] [--probe IPv4]\n"
        << "  " << program << " watch-events [--input-dir DIR] [--poll-ms N] [--max-polls N]\n"
        << "\nExamples:\n"
        << "  " << program << " show-routes --input-dir ./sample\n"
        << "  " << program << " explain-lookup 172.16.10.5 --input-dir ./sample\n"
        << "  " << program << " replay-events --input-dir ./sample --probe 172.16.10.5\n";
}

volatile std::sig_atomic_t gStopRequested = 0;
void handleSignal(int) { gStopRequested = 1; }

int runReplay(Router& router, const std::filesystem::path& eventsPath,
              const std::optional<std::string>& probe) {
    std::vector<Json> events = loadEvents(eventsPath);
    std::stable_sort(events.begin(), events.end(), [](const Json& a, const Json& b) {
        return eventTimestamp(a, 0) < eventTimestamp(b, 0);
    });
    std::cout << "Replaying " << events.size() << " event(s) from " << eventsPath.string() << ".\n";
    for (std::size_t i = 0; i < events.size(); ++i) {
        applyEvent(router, events[i], i);
        if (probe) {
            std::cout << "  Probe after event " << (i + 1) << ":\n";
            doLookup(router, *probe, true);
        }
    }
    std::cout << "\nFinal state after event replay:\n";
    printInterfaces(router);
    printRoutes(router);
    return 0;
}

int runWatch(Router& router, const std::filesystem::path& eventsPath,
             int pollMs, int maxPolls) {
    std::signal(SIGINT, handleSignal);
    std::size_t cursor = 0;
    int polls = 0;
    std::cout << "Watching " << eventsPath.string() << " every " << pollMs
              << " ms. Append new events to the JSON array; press Ctrl+C to stop.\n";
    while (!gStopRequested && (maxPolls == 0 || polls < maxPolls)) {
        try {
            const std::vector<Json> events = loadEvents(eventsPath);
            if (events.size() < cursor) {
                std::cout << "Event file became shorter; restarting from its first event.\n";
                cursor = 0;
            }
            while (cursor < events.size()) {
                applyEvent(router, events[cursor], cursor);
                ++cursor;
            }
        } catch (const std::exception& e) {
            std::cerr << "WATCH WARNING: " << e.what() << '\n';
        }
        ++polls;
        if (maxPolls == 0 || polls < maxPolls)
            std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
    }
    std::cout << "Watch stopped. Processed " << cursor << " event(s).\n";
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        if (argc < 2 || std::string(argv[1]) == "help" || std::string(argv[1]) == "--help" ||
            std::string(argv[1]) == "-h") {
            printUsage(argv[0]);
            return argc < 2 ? 1 : 0;
        }

        const std::string command = argv[1];
        int index = 2;
        std::string positionalIp;
        if (command == "lookup" || command == "explain-lookup") {
            if (index >= argc || std::string(argv[index]).rfind("--", 0) == 0)
                throw std::runtime_error(command + " requires a destination IPv4 address");
            positionalIp = argv[index++];
        }

        std::filesystem::path inputDir = ".";
        int pollMs = 1000;
        int maxPolls = 0;
        std::optional<std::string> probe;
        for (; index < argc; ++index) {
            const std::string option = argv[index];
            if (option == "--input-dir") {
                inputDir = getOptionValue(index, argc, argv, option);
            } else if (option == "--poll-ms") {
                pollMs = std::stoi(getOptionValue(index, argc, argv, option));
            } else if (option == "--max-polls") {
                maxPolls = std::stoi(getOptionValue(index, argc, argv, option));
            } else if (option == "--probe") {
                probe = getOptionValue(index, argc, argv, option);
            } else {
                throw std::runtime_error("unknown option '" + option + "'");
            }
        }

        if (command == "help") {
            printUsage(argv[0]);
            return 0;
        }
        if (command != "show-interfaces" && command != "show-routes" &&
            command != "lookup" && command != "explain-lookup" && command != "validate" &&
            command != "replay-events" && command != "watch-events") {
            throw std::runtime_error("unknown command '" + command + "'");
        }
        if (pollMs < 100 || pollMs > 600000)
            throw std::runtime_error("--poll-ms must be between 100 and 600000");
        if (maxPolls < 0) throw std::runtime_error("--max-polls cannot be negative");
        if (probe) parseIPv4(*probe);

        Router router = loadRouter(inputDir);
        if (command == "show-interfaces") {
            printInterfaces(router);
        } else if (command == "show-routes") {
            printRoutes(router);
        } else if (command == "lookup") {
            return doLookup(router, positionalIp, false);
        } else if (command == "explain-lookup") {
            return doLookup(router, positionalIp, true);
        } else if (command == "validate") {
            printValidation(router);
        } else if (command == "replay-events") {
            return runReplay(router, inputDir / "events.json", probe);
        } else if (command == "watch-events") {
            return runWatch(router, inputDir / "events.json", pollMs, maxPolls);
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << '\n';
        std::cerr << "Run '" << argv[0] << " help' for usage.\n";
        return 1;
    }
}
