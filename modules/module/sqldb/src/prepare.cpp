#include "prepare.hpp"

#include "postgres.hpp"
#include "sql_store.hpp"

#include <iostream>

namespace sqldb {

int plan_command(const std::string &uri, const ds::Schemas &schemas, bool apply) {
  const auto tables = store_tables(schemas);
  if (!tables.ok()) {
    std::cerr << tables.error << "\n";
    return 1;
  }
  const PostgresDialect dialect;
  const auto result = apply ? apply_database(uri, tables.value, dialect)
                            : plan_database(uri, tables.value, dialect);
  if (!result.ok()) {
    std::cerr << result.error << "\n";
    return 1;
  }
  const auto &plan = result.value;
  for (const auto &statement : plan.statements)
    std::cout << statement;
  if (!plan.refused.empty()) {
    std::cerr << "Refused; make these changes by hand, then run again"
              << (apply ? ". Nothing was applied:\n" : ":\n");
    for (const auto &line : plan.refused)
      std::cerr << "  " << line;
    return 2;
  }
  if (plan.statements.empty())
    std::cerr << "The database matches the schemas.\n";
  else if (apply)
    std::cerr << "Applied " << plan.statements.size() << " statement(s).\n";
  return 0;
}

std::string start_problem(const std::string &uri, const ds::Schemas &schemas) {
  const auto tables = store_tables(schemas);
  if (!tables.ok())
    return tables.error;
  const PostgresDialect dialect;
  const auto plan = plan_database(uri, tables.value, dialect);
  if (!plan.ok())
    return plan.error;
  if (!plan.value.statements.empty() || !plan.value.refused.empty())
    return "the database does not match the schemas: see --sql-plan, then --sql-apply";
  return {};
}

} // namespace sqldb
