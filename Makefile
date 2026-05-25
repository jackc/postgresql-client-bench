.PHONY: all build clean run go c ruby rust python proxy

BIN := $(CURDIR)/bin

all: build

build: go c ruby rust python proxy

go: | $(BIN)
	cd go && go build -o $(BIN)/pgx-conn ./cmd/pgx-conn
	cd go && go build -o $(BIN)/pgx-sql  ./cmd/pgx-sql

c: | $(BIN)
	$(MAKE) -C c BIN=$(BIN)

ruby:
	cd ruby && bundle install --quiet

rust: | $(BIN)
	cd rust && cargo build --release --workspace
	cp rust/target/release/postgres-bench       $(BIN)/postgres-bench
	cp rust/target/release/tokio-postgres-bench $(BIN)/tokio-postgres-bench

python:
	cd python && python -m pip install --quiet -r requirements.txt

proxy: | $(BIN)
	cd proxy && go build -o $(BIN)/proxy ./

$(BIN):
	mkdir -p $(BIN)

run:
	python scripts/run-all.py all

clean:
	rm -rf $(BIN) results
	cd rust && cargo clean
	$(MAKE) -C c clean
