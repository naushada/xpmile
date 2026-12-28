#ifndef DATASTORE_QUERY_HPP
#define DATASTORE_QUERY_HPP

/**
 * @file query.hpp
 * @brief Database-neutral values, filters and changes
 *        (docs/design/sqldb/sqldb-design.md, section 2.2).
 */

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ds {

struct Value;
using Array    = std::vector<Value>;
using Document = std::map<std::string, Value>;

struct Timestamp {
  std::int64_t ms = 0; ///< since the Unix epoch
  bool operator==(const Timestamp &o) const { return ms == o.ms; }
};
struct Decimal {
  std::string text;
  bool operator==(const Decimal &o) const { return text == o.text; }
};
struct Bytes {
  std::vector<std::uint8_t> data;
  bool operator==(const Bytes &o) const { return data == o.data; }
};

struct Value {
  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string,
               Timestamp, Decimal, Bytes, Array, Document>
      v;

  Value() : v(nullptr) {}
  Value(std::nullptr_t) : v(nullptr) {}
  Value(bool b) : v(b) {}
  Value(int i) : v(static_cast<std::int64_t>(i)) {}
  Value(std::int64_t i) : v(i) {}
  Value(double d) : v(d) {}
  Value(const char *s) : v(std::string(s)) {} // not the bool overload
  Value(std::string s) : v(std::move(s)) {}
  Value(Timestamp t) : v(t) {}
  Value(Decimal d) : v(std::move(d)) {}
  Value(Bytes b) : v(std::move(b)) {}
  Value(Array a) : v(std::move(a)) {}
  Value(Document d) : v(std::move(d)) {}

  bool operator==(const Value &o) const { return v == o.v; }
};

/// A collection is always named with its namespace ("xpmile" or "idp").
struct Collection {
  std::string ns;
  std::string name;
};

/// Conditions that must all hold. Field names are dotted paths.
class Filter {
public:
  enum class Op { Equals, OneOf, AtLeast, AtMost, NotEqual, Absent, Element };
  struct Condition {
    Op                     op;
    std::string            field;
    Array                  values;  ///< one value, except OneOf (any) and none
    std::vector<Condition> element; ///< Element: all on the same array element
  };

  Filter &equals(std::string f, Value v) { return add(Op::Equals, std::move(f), {std::move(v)}); }
  Filter &one_of(std::string f, Array v) { return add(Op::OneOf, std::move(f), std::move(v)); }
  Filter &at_least(std::string f, Value v) { return add(Op::AtLeast, std::move(f), {std::move(v)}); }
  Filter &at_most(std::string f, Value v) { return add(Op::AtMost, std::move(f), {std::move(v)}); }
  Filter &not_equal(std::string f, Value v) { return add(Op::NotEqual, std::move(f), {std::move(v)}); }
  Filter &absent(std::string f) { return add(Op::Absent, std::move(f), {}); }
  Filter &element(std::string f, const Filter &each) {
    conditions_.push_back({Op::Element, std::move(f), {}, each.conditions_});
    return *this;
  }

  /// Every record. update() and remove() refuse an empty filter without it.
  static Filter all() {
    Filter f;
    f.all_ = true;
    return f;
  }

  const std::vector<Condition> &conditions() const { return conditions_; }
  bool matches_everything() const { return conditions_.empty(); }
  bool explicitly_all() const { return all_; }

private:
  Filter &add(Op op, std::string field, Array values) {
    conditions_.push_back({op, std::move(field), std::move(values), {}});
    return *this;
  }
  std::vector<Condition> conditions_;
  bool                   all_ = false;
};

/// What update() does to each matching record.
class Change {
public:
  enum class Op { Set, Increment, Append };
  struct Step {
    Op          op;
    std::string field;
    Value       value;
  };

  Change &set(std::string f, Value v) { return add(Op::Set, std::move(f), std::move(v)); }
  Change &increment(std::string f, std::int64_t by) { return add(Op::Increment, std::move(f), by); }
  Change &append(std::string f, Value v) { return add(Op::Append, std::move(f), std::move(v)); }

  const std::vector<Step> &steps() const { return steps_; }

private:
  Change &add(Op op, std::string field, Value v) {
    steps_.push_back({op, std::move(field), std::move(v)});
    return *this;
  }
  std::vector<Step> steps_;
};

/// Which fields to return: either a list to include or one to leave out.
struct Fields {
  std::vector<std::string> include;
  std::vector<std::string> exclude;
};

} // namespace ds

#endif // DATASTORE_QUERY_HPP
