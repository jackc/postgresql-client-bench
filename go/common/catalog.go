package common

import (
	"encoding/json"
	"fmt"
	"os"
)

type Scenario struct {
	Name          string `json:"name"`
	SQL           string `json:"sql"`
	Mode          string `json:"mode"`
	ResultFormat  string `json:"result_format"`
	Scan          string `json:"scan"`
	ExpectedRows  int    `json:"expected_rows"`
	Params        []any  `json:"params"`
	Iterations    int    `json:"iterations"`
	Warmup        int    `json:"warmup"`
}

type catalog struct {
	Scenarios []Scenario `json:"scenarios"`
}

func LoadScenario(path, name string) (Scenario, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return Scenario{}, fmt.Errorf("read catalog %s: %w", path, err)
	}
	var c catalog
	if err := json.Unmarshal(data, &c); err != nil {
		return Scenario{}, fmt.Errorf("parse catalog: %w", err)
	}
	for _, s := range c.Scenarios {
		if s.Name == name {
			return s, nil
		}
	}
	return Scenario{}, fmt.Errorf("scenario %q not in %s", name, path)
}
