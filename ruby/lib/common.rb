require 'json'
require 'optparse'

module Bench
  def self.parse_flags
    f = {
      scenario: nil,
      catalog: 'scripts/scenarios.json',
      iterations: nil,
      warmup: nil,
      host: ENV['PGHOST'] || 'localhost',
      port: 5432,
      user: ENV['PGUSER'] || 'postgres',
      password: ENV['PGPASSWORD'] || 'postgres',
      db: ENV['PGDATABASE'] || 'postgres',
      output: '-',
      emit_raw: false,
      proxy_mark: false,
    }
    OptionParser.new do |op|
      op.on('--scenario=NAME') { |v| f[:scenario] = v }
      op.on('--catalog=PATH')  { |v| f[:catalog] = v }
      op.on('--iterations=N')  { |v| f[:iterations] = v.to_i }
      op.on('--warmup=N')      { |v| f[:warmup] = v.to_i }
      op.on('--host=H')        { |v| f[:host] = v }
      op.on('--port=N')        { |v| f[:port] = v.to_i }
      op.on('--user=U')        { |v| f[:user] = v }
      op.on('--password=P')    { |v| f[:password] = v }
      op.on('--db=D')          { |v| f[:db] = v }
      op.on('--output=PATH')   { |v| f[:output] = v }
      op.on('--emit-raw')      { f[:emit_raw] = true }
      op.on('--proxy-mark')    { f[:proxy_mark] = true }
    end.parse!
    abort 'scenario required' unless f[:scenario]
    f
  end

  def self.load_scenario(path, name)
    cat = JSON.parse(File.read(path))
    s = cat['scenarios'].find { |x| x['name'] == name }
    raise "scenario #{name} not in #{path}" unless s
    if (i = $cli_iterations); s['iterations'] = i; end
    if (w = $cli_warmup) && w >= 0; s['warmup'] = w; end
    s
  end

  def self.apply_overrides(scen, flags)
    scen = scen.dup
    scen['iterations'] = flags[:iterations] if flags[:iterations] && flags[:iterations] > 0
    scen['warmup']     = flags[:warmup]     if flags[:warmup]     && flags[:warmup]     >= 0
    scen
  end

  def self.run(scen, &block)
    warmup    = scen['warmup']
    iterations = scen['iterations']
    measured = iterations - warmup
    warmup.times { block.call }
    yield_mark if @mark_fn && @mark_fn
    wall_start = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
    timings = Array.new(measured)
    measured.times do |i|
      t = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
      block.call
      timings[i] = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - t
    end
    wall = (Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - wall_start) / 1e9
    [timings, wall]
  end

  def self.summarize(t)
    sorted = t.sort
    n = t.length
    mean = t.sum.to_f / n
    sq = t.reduce(0.0) { |a, v| a + (v - mean) ** 2 }
    {
      min: sorted.first,
      p50: sorted[((n - 1) * 0.50).to_i],
      p95: sorted[((n - 1) * 0.95).to_i],
      p99: sorted[((n - 1) * 0.99).to_i],
      p999: sorted[((n - 1) * 0.999).to_i],
      max: sorted.last,
      mean: mean,
      stddev: Math.sqrt(sq / n),
    }
  end

  def self.emit_ok(flags, scen, meta, timings, wall, started)
    out = {
      schema_version: 1,
      status: 'ok',
      driver: meta[:driver],
      language: 'ruby',
      library: meta[:library],
      library_version: meta[:library_version],
      runtime_version: RUBY_VERSION,
      scenario: scen['name'],
      scenario_resolved: scen,
      actual_result_format: meta[:actual_format],
      iterations: scen['iterations'],
      warmup: scen['warmup'],
      measured_iterations: timings.length,
      host: flags[:host],
      port: flags[:port],
      started_at: started,
      wall_seconds: wall,
      summary_ns: summarize(timings),
    }
    out[:timings_ns] = timings if flags[:emit_raw]
    write_json(flags[:output], out)
  end

  def self.emit_skipped(flags, scen, meta, reason)
    out = {
      schema_version: 1,
      status: 'skipped',
      skip_reason: reason,
      driver: meta[:driver],
      language: 'ruby',
      library: meta[:library],
      library_version: meta[:library_version],
      runtime_version: RUBY_VERSION,
      scenario: scen['name'],
      scenario_resolved: scen,
      iterations: scen['iterations'],
      warmup: scen['warmup'],
      host: flags[:host],
      port: flags[:port],
      started_at: Time.now.utc.iso8601(9),
    }
    write_json(flags[:output], out)
  end

  def self.write_json(path, obj)
    data = JSON.pretty_generate(obj) + "\n"
    if path == '-'
      $stdout.write(data)
    else
      File.write(path, data)
    end
  end
end
