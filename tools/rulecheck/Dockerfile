# Canonical rulecheck image. The organisers' result from this image is final.
FROM debian:bookworm-slim

ARG COBRA_COMMIT=e307aed6eed09d2989810ca6862be18a346fca81

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        ca-certificates git make byacc gcc g++ libc6-dev python3 \
 && rm -rf /var/lib/apt/lists/*

RUN git clone https://github.com/nimble-code/Cobra.git /opt/cobra \
 && cd /opt/cobra \
 && git checkout --detach "$COBRA_COMMIT" \
 && cd src && make all && cp cobra /usr/local/bin/

ENV COBRA_BIN=/usr/local/bin/cobra C_BASE=/opt/cobra/rules
COPY . /opt/rulecheck
WORKDIR /work
ENTRYPOINT ["python3", "/opt/rulecheck/rulecheck.py"]
