#!/usr/bin/env bash
# Offline runtime image from a trusted native Linux build. No registry or apt access.
set -euo pipefail
build=${1:?usage: package_linux_image.sh BUILD_DIRECTORY IMAGE_TAG}
image=${2:?missing image tag}
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/root/app/data/storage" "$stage/root/app/crash" "$stage/root/lib" "$stage/root/bin"
cp -R "$build"/{application.yaml,migrations,cnetboot_server} "$stage/root/app/"
mkdir "$stage/root/app/mapper"
find "$build/mapper" -maxdepth 1 -type f -name "*.xml" -exec cp {} "$stage/root/app/mapper/" \;
cp -L "$(command -v curl)" "$stage/root/bin/curl"
for executable in "$stage/root/app/cnetboot_server" "$stage/root/bin/curl"; do
    ldd "$executable" > "$stage/deps"
    if grep -q 'not found' "$stage/deps"; then cat "$stage/deps"; exit 1; fi
    while read -r lib; do
        cp -L "$lib" "$stage/root/lib/"
    done < <(awk '$2=="=>" && $3 ~ /^\// {print $3}' "$stage/deps")
    loader=$(awk '$1 ~ /^\// {print $1; exit}' "$stage/deps")
    install -D -m 755 "$loader" "$stage/root$loader"
done
install -D -m 644 /etc/ssl/certs/ca-certificates.crt "$stage/root/etc/ssl/certs/ca-certificates.crt"
cat > "$stage/Dockerfile" <<'EOF'
FROM scratch
COPY root/ /
COPY --chown=10001:10001 root/app/ /app/
ENV LD_LIBRARY_PATH=/lib
WORKDIR /app
USER 10001:10001
EXPOSE 8080
HEALTHCHECK --interval=5s --timeout=3s --start-period=20s --retries=6 CMD ["/bin/curl","-fsS","http://127.0.0.1:8080/health/ready"]
ENTRYPOINT ["/app/cnetboot_server"]
CMD ["serve","--config","/app/application.yaml"]
EOF
docker build --network=none --tag "$image" "$stage"
docker run --rm --network none "$image" --version
