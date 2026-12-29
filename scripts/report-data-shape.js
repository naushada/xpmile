// Read-only. Lists, per collection, each field path with the types found in it
// and how often, and how many values are duplicated where a schema wants them
// unique. No stored value is printed.
//
//   mongosh "<uri>" report-data-shape.js
function typeOf(v) {
  if (v === null) return "null";
  if (Array.isArray(v)) return "array";
  if (typeof v !== "object") return typeof v === "boolean" ? "bool" : typeof v;
  var names = { $numberInt: "int", $numberLong: "int", $numberDouble: "double",
                $numberDecimal: "decimal", $date: "timestamp", $oid: "objectid",
                $binary: "bytes" };
  var keys = Object.keys(v);
  return keys.length === 1 && names[keys[0]] ? names[keys[0]] : "object";
}

function walk(value, path, seen) {
  var type = typeOf(value);
  if (path) {
    seen[path] = seen[path] || {};
    seen[path][type] = (seen[path][type] || 0) + 1;
  }
  if (type === "array") value.forEach(function (e) { walk(e, path + "[]", seen); });
  if (type === "object")
    Object.keys(value).forEach(function (k) { walk(value[k], path ? path + "." + k : k, seen); });
}

var unique = {
  "xpmile.account": ["loginCredentials.accountCode", "personalInfo.email"],
  "xpmile.shipping": ["shipment.awbno"],
  "idp.account": ["accountCode", "email"],
  "idp.idp_signing_keys": ["kid", "active"]
};

["xpmile", "idp"].forEach(function (name) {
  var database = db.getSiblingDB(name);
  database.getCollectionNames().sort().forEach(function (collection) {
    if (collection.indexOf("system.") === 0 || /^fs\./.test(collection)) return;
    var seen = {}, count = 0;
    database.getCollection(collection).find().forEach(function (doc) {
      count++;
      walk(JSON.parse(EJSON.stringify(doc, { relaxed: false })), "", seen);
    });
    print("\n== " + name + "." + collection + ": " + count + " records");
    Object.keys(seen).sort().forEach(function (path) {
      print("  " + path + "  " + JSON.stringify(seen[path]));
    });
    (unique[name + "." + collection] || []).forEach(function (field) {
      var match = {};
      // a key may be active or not; only one may be active
      match[field] = field === "active" ? true : { $nin: [null, ""] };
      var doubled = database.getCollection(collection).aggregate([
        { $match: match },
        { $group: { _id: { $toLower: { $toString: "$" + field } }, n: { $sum: 1 } } },
        { $match: { n: { $gt: 1 } } },
        { $count: "values" }
      ]).toArray();
      print("  duplicated " + field + ": " + (doubled.length ? doubled[0].values : 0));
    });
  });
});
