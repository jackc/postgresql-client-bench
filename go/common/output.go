package common

import (
	"encoding/json"
	"os"
	"runtime"
	"time"
)

type Output struct {
	SchemaVersion       int        `json:"schema_version"`
	Status              string     `json:"status"`
	SkipReason          string     `json:"skip_reason,omitempty"`
	Driver              string     `json:"driver"`
	Language            string     `json:"language"`
	Library             string     `json:"library"`
	LibraryVersion      string     `json:"library_version"`
	RuntimeVersion      string     `json:"runtime_version"`
	Scenario            string     `json:"scenario"`
	ScenarioResolved    Scenario   `json:"scenario_resolved"`
	ActualResultFormat  string     `json:"actual_result_format"`
	Iterations          int        `json:"iterations"`
	Warmup              int        `json:"warmup"`
	MeasuredIterations  int        `json:"measured_iterations"`
	Host                string     `json:"host"`
	Port                int        `json:"port"`
	StartedAt           string     `json:"started_at"`
	WallSeconds         float64    `json:"wall_seconds"`
	SummaryNs           Summary    `json:"summary_ns"`
	TimingsNs           []int64    `json:"timings_ns,omitempty"`
}

type Meta struct {
	Driver, Library, LibraryVersion, ActualFormat string
}

func Emit(f Flags, scen Scenario, m Meta, timings []int64, wall time.Duration, started time.Time) error {
	out := Output{
		SchemaVersion:      1,
		Status:             "ok",
		Driver:             m.Driver,
		Language:           "go",
		Library:            m.Library,
		LibraryVersion:     m.LibraryVersion,
		RuntimeVersion:     runtime.Version(),
		Scenario:           scen.Name,
		ScenarioResolved:   scen,
		ActualResultFormat: m.ActualFormat,
		Iterations:         scen.Iterations,
		Warmup:             scen.Warmup,
		MeasuredIterations: len(timings),
		Host:               f.Host,
		Port:               f.Port,
		StartedAt:          started.UTC().Format(time.RFC3339Nano),
		WallSeconds:        wall.Seconds(),
		SummaryNs:          Summarize(timings),
	}
	if f.EmitRaw {
		out.TimingsNs = timings
	}
	return writeJSON(f.Output, out)
}

func EmitSkipped(f Flags, scen Scenario, driver, library, reason string) error {
	out := Output{
		SchemaVersion:    1,
		Status:           "skipped",
		SkipReason:       reason,
		Driver:           driver,
		Language:         "go",
		Library:          library,
		RuntimeVersion:   runtime.Version(),
		Scenario:         scen.Name,
		ScenarioResolved: scen,
		Iterations:       scen.Iterations,
		Warmup:           scen.Warmup,
		Host:             f.Host,
		Port:             f.Port,
		StartedAt:        time.Now().UTC().Format(time.RFC3339Nano),
	}
	return writeJSON(f.Output, out)
}

func writeJSON(path string, v any) error {
	data, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		return err
	}
	if path == "-" {
		_, err = os.Stdout.Write(append(data, '\n'))
		return err
	}
	return os.WriteFile(path, append(data, '\n'), 0o644)
}

// ApplyOverrides honors --iterations / --warmup overrides from CLI.
func ApplyOverrides(f Flags, s Scenario) Scenario {
	if f.Iterations > 0 {
		s.Iterations = f.Iterations
	}
	if f.Warmup >= 0 {
		s.Warmup = f.Warmup
	}
	return s
}
