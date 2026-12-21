FROM rust:1-slim-bookworm AS builder
RUN apt-get update \
    && apt-get install -y --no-install-recommends clang libclang-dev pkg-config \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY Cargo.toml Cargo.lock ./
COPY crates ./crates
COPY c ./c
COPY src ./src
RUN cargo build --release --locked --features native

FROM debian:bookworm-slim
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates kmod usbutils pciutils \
    && rm -rf /var/lib/apt/lists/*
COPY --from=builder /src/target/release/driveranalyzer /usr/local/bin/driveranalyzer
WORKDIR /work
ENTRYPOINT ["driveranalyzer"]
CMD ["--help"]
