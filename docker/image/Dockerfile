# Builds a Docker image that contains the GSP for running in production.
# This is based on the pre-built "base" image from docker/base, which
# must be built before.

FROM tn-base AS build

# Collect the binary and required libraries.  cpld copies the locally built
# libraries and records the Debian packages needed for the rest in
# "packages.txt".
WORKDIR /jail
RUN mkdir bin && cp /usr/local/bin/tauriond bin/
RUN touch packages.txt \
  && for b in bin/*; do cpld $b lib64 packages.txt; done \
  && sort -u -o packages.txt packages.txt

# Add extra files needed.
COPY docker/image/entrypoint.sh bin/

# Assemble the final image.
FROM debian:13-slim
COPY --from=build /jail /usr/local/
RUN apt-get update \
  && apt-get install -y --no-install-recommends $(cat /usr/local/packages.txt) \
  && rm -f /usr/local/packages.txt \
  && rm -rf /var/lib/apt/lists/*
ENV LD_LIBRARY_PATH="/usr/local/lib64"
ENV XAYAGAME_DIR="/xayagame"
ENV GLOG_log_dir="/log"
RUN mkdir -p /log /xayagame
LABEL description="Taurion GSP"
ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]
