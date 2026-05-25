#!/usr/bin/env ruby
# pg-bench: benchmark of the pg gem in default (PQexec) and prepared
# (PQprepare + PQexecPrepared) modes, with optional binary result format.

require 'time'
require 'pg'
require 'pg/basic_type_map_for_results'
require_relative 'lib/common'

flags = Bench.parse_flags
scen  = Bench.load_scenario(flags[:catalog], flags[:scenario])
scen  = Bench.apply_overrides(scen, flags)

meta = {
  driver: 'pg',
  library: 'pg',
  library_version: PG::VERSION,
  actual_format: 'text',
}

# pg gem's exec uses PQexec (text only). Skip default mode for binary requests.
if scen['mode'] == 'default' && scen['result_format'] == 'binary'
  Bench.emit_skipped(flags, scen, meta, 'pg.exec uses PQexec which only supports text format')
  exit 0
end

result_format = case scen['result_format']
                when 'binary' then 1
                else 0
                end
meta[:actual_format] = result_format == 1 ? 'binary' : 'text'

conn = PG.connect(
  host: flags[:host], port: flags[:port],
  user: flags[:user], password: flags[:password],
  dbname: flags[:db], sslmode: 'disable',
)

stmt_name = 'stmt1'
if scen['mode'] == 'prepared'
  conn.prepare(stmt_name, scen['sql'])
end

# BasicTypeMapForResults decodes server values into native Ruby objects (Integer,
# String, Float, Date, Time) for both text and binary wire formats — required to
# actually exercise per-column parsing instead of just getting a String back.
type_map = PG::BasicTypeMapForResults.new(conn)

# Volatile sink prevents the optimizer/runtime from eliding the decode.
$sink = 0

scan_consume = case scen['scan']
               when 'discard' then ->(r) { }
               when 'read-mixed' then ->(r) {
                 r.type_map = type_map
                 s = 0
                 r.each_row do |row|
                   s ^= row[0] ^ row[1].length ^ [row[2]].pack('G').unpack1('Q>') ^ row[3].jd ^ row[4].to_i
                 end
                 $sink ^= s
               }
               else ->(r) { r.getvalue(0, 0) unless r.ntuples == 0 }
               end

do_one = if scen['mode'] == 'prepared'
  -> {
    r = conn.exec_prepared(stmt_name, [], result_format)
    scan_consume.call(r)
    r.clear
  }
else
  -> {
    r = conn.exec(scen['sql'])
    scan_consume.call(r)
    r.clear
  }
end

# Warmup
scen['warmup'].times { do_one.call }

# Mark
if flags[:proxy_mark]
  r = conn.exec("SELECT 'PROXY_MARK_BEGIN'")
  r.clear
end

# Measured
measured = scen['iterations'] - scen['warmup']
timings = Array.new(measured)
started = Time.now.utc.iso8601(9)
wall_start = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
measured.times do |i|
  t = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
  do_one.call
  timings[i] = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - t
end
wall = (Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - wall_start) / 1e9

Bench.emit_ok(flags, scen, meta, timings, wall, started)
conn.close
