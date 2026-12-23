# Only used by scripts/netem_test.py: runs `tc` inside another container's network namespace,
# so the application containers need neither the tools nor extra privileges.
FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends iproute2 \
    && rm -rf /var/lib/apt/lists/*
