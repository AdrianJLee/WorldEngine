FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends cmake g++ make \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /source
COPY Services/CMakeLists.txt Services/
COPY Services/Relay/ Services/Relay/
COPY cmake/WorldNetwork.cmake cmake/
COPY third_party/libdatachannel/deps/libjuice/CMakeLists.txt third_party/libdatachannel/deps/libjuice/LICENSE third_party/libdatachannel/deps/libjuice/
COPY third_party/libdatachannel/deps/libjuice/cmake/ third_party/libdatachannel/deps/libjuice/cmake/
COPY third_party/libdatachannel/deps/libjuice/include/ third_party/libdatachannel/deps/libjuice/include/
COPY third_party/libdatachannel/deps/libjuice/src/ third_party/libdatachannel/deps/libjuice/src/
RUN cmake -S Services -B /build -DCMAKE_BUILD_TYPE=Release \
        -DWE_BUILD_PEERS=OFF -DWE_BUILD_FIXTURES=OFF \
    && cmake --build /build --target WorldRelay --parallel \
    && cmake --install /build --prefix /out

FROM debian:bookworm-slim
COPY --from=build /out/ /usr/local/
COPY --from=build /source/third_party/libdatachannel/deps/libjuice/ /usr/local/share/WorldRelay/libjuice/
COPY --from=build /source/Services/Relay/ /usr/local/share/WorldRelay/Relay/
USER 65532:65532
RUN /usr/local/bin/WorldRelay --help >/dev/null
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/WorldRelay"]
CMD ["--no-stdin"]
