# Stage 1: Build C++20 server binary
FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ \
    make \
    libpq-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY Makefile ./
COPY src ./src
COPY tests ./tests
COPY migrations ./migrations

RUN make test && make build

# Stage 2: Minimal runtime image
FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    libpq5 \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=builder /app/lsm-compaction-lab ./lsm-compaction-lab
COPY migrations ./migrations
COPY static ./static

ENV PORT=8080
EXPOSE 8080

CMD ["./lsm-compaction-lab"]
