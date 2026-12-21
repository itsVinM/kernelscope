FROM debian:bookworm-slim AS builder
RUN apt-get update \
    && apt-get install -y --no-install-recommends build-essential pkg-config libyaml-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY Makefile ./
COPY include ./include
COPY src ./src
RUN make

FROM debian:bookworm-slim
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates kmod usbutils pciutils \
    && rm -rf /var/lib/apt/lists/*
COPY --from=builder /src/build/driveranalyzer /usr/local/bin/driveranalyzer
WORKDIR /work
ENTRYPOINT ["driveranalyzer"]
CMD ["--help"]
